// SPDX-License-Identifier: Apache-2.0
#include <core/Environment.hpp>
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <memory_resource>
#include <optional>
#include <random>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "FuzzRowOptions.hpp"
#include "FuzzTargets.hpp"
#include "ModuleGenerator.hpp"
#include <Comparison.hpp>
#include <Corpus.hpp>
#include <Crossings.hpp>
#include <DifferentialRunner.hpp>
#include <Observation.hpp>
#include <ProcessRunner.hpp>
#include <WasmtimeOracle.hpp>
#include <WorkBudget.hpp>
#include <isoline/Features.hpp>
#include <isoline/HostTarget.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/testing/TableTarget.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/EnvironmentNumber.hpp>
#include <isoline/execution/testing/RequireGuardPages.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/numerics/CanonicalNan.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/ValidationError.hpp>
#include <testing/ScratchDirectory.hpp>

using namespace isoline;
using isoline::fuzz::generateModule;
using isoline::fuzz::GeneratorFeatures;
using isoline::fuzz::GeneratorLimits;
using isoline::fuzz::GeneratorMode;
using isoline::fuzz::maxFunctionInstructions;
using isoline::fuzz::maxModuleBytes;

namespace
{

/// How many fixed-seed entropy buffers the cases generate from.
constexpr auto SeedCount = uint32_t { 5'000 };

/// The first of them whose modules are run to see which poll sites they reach: running is slow, and the
/// program shapes reach every site within the first few dozen.
constexpr auto PollSeedCount = uint32_t { 200 };

/// The longest of them.
constexpr auto MaxEntropyBytes = uint64_t { 4'096 };

/// A SplitMix64 stream: the fixed seeds' bytes, the same on every host.
class SplitMix
{
  public:
    explicit SplitMix(uint64_t seed): _state { seed } {}

    [[nodiscard]] uint64_t next() noexcept
    {
        _state += 0x9E37'79B9'7F4A'7C15U;
        auto mixed = _state;
        mixed = (mixed ^ (mixed >> 30U)) * 0xBF58'476D'1CE4'E5B9U;
        mixed = (mixed ^ (mixed >> 27U)) * 0x94D0'49BB'1331'11EBU;
        return mixed ^ (mixed >> 31U);
    }

  private:
    uint64_t _state;
};

/// @p count bytes of @p value.
[[nodiscard]] std::vector<std::byte> filled(std::size_t count, uint8_t value)
{
    return std::vector<std::byte>(count, std::byte { value });
}

/// @p count bytes of the SplitMix stream of @p seed.
[[nodiscard]] std::vector<std::byte> randomBytes(std::size_t count, uint64_t seed)
{
    auto stream = SplitMix { seed };
    auto bytes = std::vector<std::byte> {};
    bytes.reserve(count);
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        bytes.push_back(static_cast<std::byte>(stream.next() & 0xFFU));
    return bytes;
}

/// Fixed-seed buffer @p index: the empty one, MaxEntropyBytes of 0xFF and of 0x00, then random bytes of a
/// random length up to MaxEntropyBytes.
[[nodiscard]] std::vector<std::byte> entropyOf(uint32_t index)
{
    switch (index)
    {
        case 0: return {};
        case 1: return filled(MaxEntropyBytes, 0xFF);
        case 2: return filled(MaxEntropyBytes, 0x00);
        default: break;
    }
    auto lengths = SplitMix { index };
    return randomBytes(lengths.next() % (MaxEntropyBytes + 1), index);
}

/// Why a module did not load, as text.
[[nodiscard]] std::string describe(validate::ModuleError const& error)
{
    if (auto const* validation = std::get_if<validate::ValidationError>(&error))
        return validate::specMessage(*validation) + " in function " + std::to_string(validation->function)
               + " at instruction " + std::to_string(validation->instruction);
    return binary::specMessage(std::get<binary::DecodeError>(error));
}

/// @p module, loaded under the generator's features; fails the case when it does not load.
[[nodiscard]] std::shared_ptr<validate::ValidatedModule const> loaded(std::span<std::byte const> module,
                                                                      uint32_t index)
{
    // GC bodies load: GeneratorMode::Compiled draws GC since the compiler compiles it (P20b), as
    // GeneratorMode::GarbageCollection does.
    auto result = validate::ValidatedModule::load(module,
                                                  GeneratorFeatures,
                                                  binary::DecodeLimits {},
                                                  validate::BodyOrder::InSectionOrder,
                                                  differential::ComparedUnrunnableProposals);
    if (!result)
        UNSCOPED_INFO("entropy " << index << ": " << describe(result.error()));
    REQUIRE(result.has_value());
    return std::move(*result);
}

/// The OpcodeTable rows the generator must reach: every instruction its features decode.
[[nodiscard]] std::set<binary::Opcode> rowsInTheCut()
{
    auto rows = std::set<binary::Opcode> {};
    for (auto const& row: binary::OpcodeTable)
        if (fuzz::NonGcGeneratorFeatures.includes(row.required))
            rows.insert(row.opcode);
    return rows;
}

/// Every OperationForm enumerator.
[[nodiscard]] std::set<interpreter::OperationForm> everyOperationForm()
{
    using enum interpreter::OperationForm;
    return { Nullary,     Unary, Binary, BinaryImmediate, Move, Load, Store, Branch, BranchMove,
             BranchTable, Call,  Bulk,   Special };
}

/// The forms of the operations @p module lowers to, under the Switch dispatch.
[[nodiscard]] std::set<interpreter::OperationForm> loweredForms(validate::ValidatedModule const& module)
{
    auto const lowered =
        interpreter::lower(module,
                           interpreter::LoweringConfig { .mode = runtime::ExecutionMode::Deterministic,
                                                         .dispatch = interpreter::Dispatch::Switch },
                           std::make_shared<runtime::CountingArena>(differential::LoweringBudget,
                                                                    *std::pmr::new_delete_resource()));
    REQUIRE(lowered.has_value());
    auto forms = std::set<interpreter::OperationForm> {};
    for (auto const& function: (*lowered)->functions())
    {
        auto const code = std::span<interpreter::Word const> { function.code };
        auto offset = std::size_t { 0 };
        while (offset < code.size())
        {
            auto const operation = interpreter::operationOfHeader(code[offset]);
            forms.insert(interpreter::operationRow(operation).form);
            offset += interpreter::operationExtent(operation, code.subspan(offset));
        }
    }
    return forms;
}

/// The poll sites the reference reached in @p module's observed run.
[[nodiscard]] std::set<runtime::PollSite> reachedPollSites(std::span<std::byte const> module, uint32_t index)
{
    auto participants = std::vector<differential::Participant> {};
    participants.push_back(differential::referenceParticipant());
    participants.push_back(differential::interpreterParticipant(interpreter::Dispatch::Switch));
    auto const runner = differential::DifferentialRunner {
        std::move(participants), differential::Lane::Deterministic, differential::FuzzLimits, {}
    };
    auto const observations = runner.observe(module, differential::seedBytes(index));
    REQUIRE(observations.has_value());
    auto sites = std::set<runtime::PollSite> {};
    auto const collect = [&](differential::Observation const& observation) {
        for (auto const site:
             std::views::iota(uint8_t { 0 }, uint8_t { std::to_underlying(runtime::LastPollSite) + 1 }))
            if (observation.polls[site] != 0)
                sites.insert(static_cast<runtime::PollSite>(site));
    };
    for (auto const& observation: *observations)
    {
        if (observation.mode != differential::ObservationMode::Observed || !observation.observation)
            continue;
        collect(observation.observation->instantiated);
        for (auto const& call: observation.observation->calls)
            collect(call);
    }
    return sites;
}

/// Every PollSite a module's code can poll at: every enumerator but the embedder's own, and the atomic ones.
[[nodiscard]] std::set<runtime::PollSite> everyPollSite()
{
    auto sites = std::set<runtime::PollSite> {};
    for (auto const site:
         std::views::iota(uint8_t { 0 }, uint8_t { std::to_underlying(runtime::LastPollSite) + 1 }))
        sites.insert(static_cast<runtime::PollSite>(site));
    // The embedder's own poll (Store::poll()), which no module's code reaches.
    sites.erase(runtime::PollSite::HostBulk);
    // The atomic sites: the generator makes no threads instruction until its threads lanes (P21 Task 13), and
    // no engine runs one before them.
    sites.erase(runtime::PollSite::Atomic);
    sites.erase(runtime::PollSite::AtomicWait);
    // A GC object's allocation, which the generator reaches once it generates GC modules (P20 Task 14).
    sites.erase(runtime::PollSite::Allocation);
    return sites;
}

/// A shape of branch to a loop's label: each must be generated, so that the interpreter's loop polls are
/// reached from every kind of transfer.
enum class LoopBranch : uint8_t
{
    BrIf,
    FusedBrIf,       ///< A comparison right before the br_if, which the interpreter fuses.
    BackEdge,        ///< A `br_if 0` that ends its loop on a local.get: a random body's counted back edge.
    FusedBackEdge,   ///< A back edge with a comparison right before it.
    FixtureBackEdge, ///< A back edge of a fixed program shape: the exception churn's local.tee, br_if 0.
    BrTable,
    BrOnNull,
    Catch,
};

/// Whether @p row is a comparison of two numbers to an i32.
[[nodiscard]] bool isComparison(binary::OpcodeInfo const& row)
{
    using enum binary::OpcodeSignature;
    auto const relation = row.text.substr(row.text.find('.') + 1);
    auto const isBinaryToI32 = row.signature == I32I32ToI32 || row.signature == I64I64ToI32
                               || row.signature == F32F32ToI32 || row.signature == F64F64ToI32;
    return isBinaryToI32
           && std::ranges::any_of(std::to_array<std::string_view>({ "eq", "ne", "lt", "gt", "le", "ge" }),
                                  [&](std::string_view prefix) { return relation.starts_with(prefix); });
}

/// The shape of a back edge, a `br_if 0` that ends its loop, after @p previous.
[[nodiscard]] LoopBranch backEdgeShape(binary::Opcode previous)
{
    if (isComparison(binary::opcodeInfo(previous)))
        return LoopBranch::FusedBackEdge;
    return previous == binary::Opcode::LocalGet ? LoopBranch::BackEdge : LoopBranch::FixtureBackEdge;
}

/// The branches to a loop's label @p function holds, counted by shape.
[[nodiscard]] std::map<LoopBranch, uint64_t> loopBranches(binary::Function const& function)
{
    using binary::Opcode;
    // The opcode that opened each enclosing block, innermost last; the function's own block first.
    auto blocks = std::vector<Opcode> { Opcode::Block };
    auto const isLoop = [&](uint32_t label) {
        return label < blocks.size() && blocks[blocks.size() - 1 - label] == Opcode::Loop;
    };
    auto found = std::map<LoopBranch, uint64_t> {};
    auto previous = Opcode::Nop;
    for (auto const index: std::views::iota(std::size_t { 0 }, function.body.size()))
    {
        auto const& instruction = function.body[index];
        switch (instruction.opcode)
        {
            case Opcode::BrIf:
                if (isLoop(instruction.a))
                {
                    auto const isBackEdge = instruction.a == 0 && index + 1 < function.body.size()
                                            && function.body[index + 1].opcode == Opcode::End;
                    if (isBackEdge)
                        ++found[backEdgeShape(previous)];
                    else
                        ++found[isComparison(binary::opcodeInfo(previous)) ? LoopBranch::FusedBrIf
                                                                           : LoopBranch::BrIf];
                }
                break;
            case Opcode::BrTable:
                for (auto const label: binary::labelsOf(function, instruction))
                    if (isLoop(label))
                        ++found[LoopBranch::BrTable];
                break;
            case Opcode::BrOnNull:
                if (isLoop(instruction.a))
                    ++found[LoopBranch::BrOnNull];
                break;
            case Opcode::TryTable:
                for (auto const& clause: binary::catchClausesOf(function, instruction))
                    if (isLoop(clause.label))
                        ++found[LoopBranch::Catch];
                blocks.push_back(Opcode::TryTable);
                break;
            case Opcode::Block:
            case Opcode::Loop:
            case Opcode::If: blocks.push_back(instruction.opcode); break;
            case Opcode::End: blocks.pop_back(); break;
            default: break;
        }
        previous = instruction.opcode;
    }
    return found;
}

} // namespace

TEST_CASE("ModuleGenerator.alwaysValidates")
{
    for (auto const index: std::views::iota(uint32_t { 0 }, SeedCount))
    {
        auto const module = generateModule(entropyOf(index), GeneratorLimits {});
        [[maybe_unused]] auto const validated = loaded(module, index);
    }
}

TEST_CASE("ModuleGenerator.mContourDrawsOnlyCompiledFeatures")
{
    // A fuzz-table row of feature set m-contour (FuzzRowOptions.hpp) generates within the compiled engine's
    // features alone, which every engine runs: so its runs are never Inconclusive, and Contour's features
    // (P9's static_assert) are among them. In both lanes, both engine sets, and whichever generator mode the
    // seed's high half would have picked.
    auto const options =
        fuzz::parseFuzzRowOptions(std::to_array<std::string_view>({ "-isoline_features=m-contour" }));
    REQUIRE(options);
    for (auto const index: std::views::iota(uint32_t { 0 }, SeedCount))
    {
        auto const entropy = entropyOf(index);
        auto const engines = index % 4 < 2 ? fuzz::EngineSet::Explicit : fuzz::EngineSet::WithGuardPages;
        auto const& lane = fuzz::DifferentialLanes[index % fuzz::DifferentialLanes.size()];
        auto const selection = fuzz::selectionFor(*options, engines);
        auto const input =
            fuzz::DifferentialInput { .seed = (uint64_t { index } << 32U) | index, .moduleEntropy = entropy };
        auto const module = fuzz::differentialModule(input, lane, engines, selection.modes);
        // Within what the compiled engine runs, GC bodies included (P20b), so loaded as its engine row does.
        auto const validated = validate::ValidatedModule::load(module,
                                                               compiler::compiledFeatures(),
                                                               binary::DecodeLimits {},
                                                               validate::BodyOrder::InSectionOrder,
                                                               differential::ComparedUnrunnableProposals);
        if (!validated)
            UNSCOPED_INFO("entropy " << index << ": " << describe(validated.error()));
        REQUIRE(validated.has_value());
    }
}

TEST_CASE("ModuleGenerator.isDeterministic")
{
    constexpr auto Seeds = uint32_t { 200 };
    // By digest: distinct digests are distinct modules.
    auto distinct = std::set<uint64_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, Seeds))
    {
        auto const entropy = entropyOf(index);
        auto const first = generateModule(entropy, GeneratorLimits {});
        CHECK(first == generateModule(entropy, GeneratorLimits {}));
        distinct.insert(differential::memoryDigest(first));
    }
    // The entropy drives the module: different buffers build different modules, short ones aside.
    CHECK(distinct.size() >= Seeds * 9 / 10);
}

TEST_CASE("ModuleGenerator.coversEveryOpcodeRow")
{
    auto missingRows = rowsInTheCut();
    auto missingForms = everyOperationForm();
    auto missingSites = everyPollSite();
    for (auto const index: std::views::iota(uint32_t { 0 }, SeedCount))
    {
        if (missingRows.empty() && missingForms.empty() && (missingSites.empty() || index >= PollSeedCount))
            break;
        auto const module = generateModule(entropyOf(index), GeneratorLimits {});
        auto const validated = loaded(module, index);
        for (auto const& function: validated->module().code)
            for (auto const& instruction: function.body)
                missingRows.erase(instruction.opcode);
        for (auto const form: loweredForms(*validated))
            missingForms.erase(form);
        if (!missingSites.empty() && index < PollSeedCount)
            for (auto const site: reachedPollSites(module, index))
                missingSites.erase(site);
    }
    for (auto const opcode: missingRows)
        UNSCOPED_INFO("never generated: " << binary::opcodeInfo(opcode).text);
    for (auto const form: missingForms)
        UNSCOPED_INFO("never lowered to: OperationForm " << int { std::to_underlying(form) });
    for (auto const site: missingSites)
        UNSCOPED_INFO("never polled at: PollSite " << int { std::to_underlying(site) });
    CHECK(missingRows.empty());
    CHECK(missingForms.empty());
    CHECK(missingSites.empty());
}

TEST_CASE("ModuleGenerator.boundedOutput")
{
    constexpr auto EntropyBytes = std::size_t { 64 } << 10;
    auto const limitRows = std::to_array<GeneratorLimits>({
        GeneratorLimits {},
        { .maxFunctions = 0, .maxBodyInstructions = 400, .maxNesting = 16 },
        { .maxFunctions = 1, .maxBodyInstructions = 0, .maxNesting = 0 },
        { .maxFunctions = 2, .maxBodyInstructions = 40, .maxNesting = 2 },
        { .maxFunctions = 3, .maxBodyInstructions = 2'000, .maxNesting = 40 },
    });
    auto const entropies = std::to_array<std::vector<std::byte>>({
        filled(EntropyBytes, 0xFF),
        filled(EntropyBytes, 0x00),
        filled(EntropyBytes, 0x80),
        randomBytes(EntropyBytes, 1),
        randomBytes(EntropyBytes, 2),
        randomBytes(EntropyBytes, 3),
    });
    for (auto const& limits: limitRows)
    {
        auto longestBody = uint64_t { 0 };
        for (auto const& entropy: entropies)
        {
            auto const module = generateModule(entropy, limits);
            CHECK(module.size() <= maxModuleBytes(limits));
            auto const validated = loaded(module, limits.maxBodyInstructions);
            // The tails add the fused run's two functions and the extra ones.
            CHECK(validated->module().code.size() <= limits.maxFunctions + 2 + limits.maxExtraFunctions);
            for (auto const& function: validated->module().code)
            {
                CHECK(function.body.size() <= maxFunctionInstructions(limits));
                longestBody = std::max(longestBody, uint64_t { function.body.size() });
            }
        }
        // The bound is not vacuous: 64 KiB of entropy fills a body to most of its budget.
        if (limits.maxFunctions != 0)
            CHECK(longestBody * 2 >= limits.maxBodyInstructions);
    }
}

TEST_CASE("ModuleGenerator.branchesToLoopsInEveryShape")
{
    auto missing = std::set<LoopBranch> {
        LoopBranch::BrIf,          LoopBranch::FusedBrIf,       LoopBranch::BackEdge,
        LoopBranch::FusedBackEdge, LoopBranch::FixtureBackEdge, LoopBranch::BrTable,
        LoopBranch::BrOnNull,      LoopBranch::Catch,
    };
    for (auto const index: std::views::iota(uint32_t { 0 }, SeedCount))
    {
        if (missing.empty())
            break;
        auto const module = generateModule(entropyOf(index), GeneratorLimits {});
        // Held for the loop: a temporary in the range's initializer lives only as long as the loop where
        // the compiler implements C++23's lifetime extension there (P2718), which GCC 14 does not.
        auto const validated = loaded(module, index);
        for (auto const& function: validated->module().code)
            for (auto const& [shape, count]: loopBranches(function))
                missing.erase(shape);
    }
    for (auto const shape: missing)
        UNSCOPED_INFO("never branched to a loop as LoopBranch " << int { std::to_underlying(shape) });
    CHECK(missing.empty());
}

TEST_CASE("ModuleGenerator.fusedBranchesToLoopsAreFrequent")
{
    // The generator puts a comparison right before every other br_if and every other loop back edge of a
    // random body on purpose; organically one lands there far less often. A floor of a third, for the back
    // edges and for the other br_ifs to loops alike, keeps either bias from being lost: the fused branch to a
    // loop is the interpreter's hottest polled transfer. The fixed shapes' back edges are left out: they are
    // never fused.
    constexpr auto Seeds = uint32_t { 1'000 };
    auto counts = std::map<LoopBranch, uint64_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, Seeds))
    {
        auto const module = generateModule(entropyOf(index), GeneratorLimits {});
        // Held for the loop: a temporary in the range's initializer lives only as long as the loop where
        // the compiler implements C++23's lifetime extension there (P2718), which GCC 14 does not.
        auto const validated = loaded(module, index);
        for (auto const& function: validated->module().code)
            for (auto const& [shape, count]: loopBranches(function))
                counts[shape] += count;
    }
    struct Floor
    {
        std::string_view name;
        LoopBranch fused;
        LoopBranch plain;
    };
    for (auto const& floor: std::to_array<Floor>({
             { .name = "back edges", .fused = LoopBranch::FusedBackEdge, .plain = LoopBranch::BackEdge },
             { .name = "other br_ifs to loops", .fused = LoopBranch::FusedBrIf, .plain = LoopBranch::BrIf },
         }))
    {
        auto const fused = counts[floor.fused];
        auto const all = fused + counts[floor.plain];
        INFO(floor.name << ": " << fused << " of " << all << " fused");
        REQUIRE(all > 0);
        CHECK(fused * 3 >= all);
    }
}

TEST_CASE("ModuleGenerator.oracleModeImportsNothing")
{
    constexpr auto Seeds = uint32_t { 500 };
    auto numberParams = uint64_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, Seeds))
    {
        auto const module = generateModule(entropyOf(index), GeneratorLimits {}, GeneratorMode::Oracle);
        auto const validated = loaded(module, index);
        auto const& decoded = validated->module();
        CHECK(decoded.imports.empty());
        // Every export takes numbers and returns numbers or vectors, as the oracle passes them.
        for (auto const& function: decoded.code)
        {
            auto const& type = decoded.funcType(function.typeIndex);
            for (auto const& param: type.params)
                CHECK(param.kind != binary::ValueKind::V128);
            for (auto const& param: type.params)
                CHECK(param.kind != binary::ValueKind::Ref);
            for (auto const& result: type.results)
                CHECK(result.kind != binary::ValueKind::Ref);
            numberParams += type.params.size();
        }
    }
    CHECK(numberParams > 0);
}

TEST_CASE("ModuleGenerator.tailsReachFusedRunsAndWideModules")
{
    // Inputs of the differential target's -max_len (8 KiB): now and then the entropy left after the module's
    // own entities builds the tails. A fused pair over one entry of a call's or a block's values, which
    // lowering once read before its stack's buffer; and thousands of globals and functions, which a store
    // appending them at a cost per append instantiated in quadratic time.
    constexpr auto Seeds = uint32_t { 200 };
    constexpr auto Wide = std::size_t { 1'000 };
    auto fusedRuns = 0;
    auto wideGlobals = 0;
    auto wideFunctions = 0;
    for (auto const index: std::views::iota(uint32_t { 0 }, Seeds))
    {
        auto const module =
            generateModule(randomBytes(std::size_t { 8 } << 10, 1'000 + index), GeneratorLimits {});
        auto const validated = loaded(module, index);
        auto const& decoded = validated->module();
        if (decoded.globals.size() > Wide)
            ++wideGlobals;
        if (decoded.code.size() > Wide)
            ++wideFunctions;
        for (auto const& function: decoded.code)
        {
            auto const& body = function.body;
            if (body.size() < 4)
                continue;
            // ... call or end, then the pair, then the body's end.
            auto const before = body[body.size() - 4].opcode;
            auto const first = body[body.size() - 3].opcode;
            auto const second = body[body.size() - 2].opcode;
            auto const fusedPair = (first == binary::Opcode::I32Mul && second == binary::Opcode::I32Add)
                                   || (first == binary::Opcode::I64Mul && second == binary::Opcode::I64Add)
                                   || (first == binary::Opcode::I32Add && second == binary::Opcode::I32Load);
            if (fusedPair && (before == binary::Opcode::Call || before == binary::Opcode::End))
                ++fusedRuns;
        }
    }
    INFO("fused runs " << fusedRuns << ", wide globals " << wideGlobals << ", wide functions "
                       << wideFunctions);
    CHECK(fusedRuns > 0);
    CHECK(wideGlobals > 0);
    CHECK(wideFunctions > 0);
}

namespace
{

/// The bits of @p value when it is a float NaN other than the positive canonical one.
[[nodiscard]] std::optional<uint64_t> nonCanonicalNan(runtime::Value const& value)
{
    if (auto const* single = std::get_if<runtime::F32>(&value))
        if (numerics::isNan(*single) && single->bits != numerics::CanonicalNanF32)
            return single->bits;
    if (auto const* wide = std::get_if<runtime::F64>(&value))
        if (numerics::isNan(*wide) && wide->bits != numerics::CanonicalNanF64)
            return wide->bits;
    return std::nullopt;
}

/// Whether @p value is a float NaN.
[[nodiscard]] bool isNanValue(runtime::Value const& value)
{
    if (auto const* single = std::get_if<runtime::F32>(&value))
        return numerics::isNan(*single);
    if (auto const* wide = std::get_if<runtime::F64>(&value))
        return numerics::isNan(*wide);
    return false;
}

/// The x86-64 target of this build's host ABI with every x86-64 CPU feature, selecting by SelectionTable and
/// counting the rows: compile-only, so it runs on every host.
[[nodiscard]] std::unique_ptr<compiler::x86_64::testing::TableTarget> countingTarget()
{
    // Every feature of x86-64: another architecture's the x86-64 target refuses.
    auto const features = compiler::machine::featuresOf(compiler::machine::Architecture::X64);
    auto target = compiler::x86_64::testing::TableTarget::create(
        compiler::machine::TargetDescription { .architecture = compiler::machine::Architecture::X64,
                                               .abi = HostOperatingSystemAbi,
                                               .features = features },
        std::vector<compiler::x86_64::SelectionRow>(compiler::x86_64::SelectionTable.begin(),
                                                    compiler::x86_64::SelectionTable.end()));
    REQUIRE(target.has_value());
    return std::move(*target);
}

/// A lane-2 runner of @p participants for @p module, every run observed by none, within the work budget the
/// differential fuzz target gives the module (differential::laneLimitsFor(), this build's slowdown).
[[nodiscard]] differential::DifferentialRunner runnerWithinBudget(
    std::vector<differential::Participant> participants, validate::ValidatedModule const& module)
{
    auto const limits = differential::laneLimitsFor(module, participants, differential::thisBuild().slowdown);
    return differential::DifferentialRunner { std::move(participants),
                                              differential::Lane::Production,
                                              limits,
                                              {},
                                              differential::ObserverPlan { .observedOneIn = 0 } };
}

/// The seeds of [0, @p seeds) this ctest entry runs: every parts-th from the part-th, where CMake splits a
/// case into entries (isolineFuzzTestApartCases' part counts) and sets ISOLINE_FUZZ_SEED_PART of
/// ISOLINE_FUZZ_SEED_PARTS; every seed when they are unset. The entries of a case take each seed once.
/// @param seeds How many seeds the whole case runs.
/// @return The entry's seeds, in their order.
[[nodiscard]] std::vector<uint32_t> seedsOfThisEntry(uint32_t seeds)
{
    auto const parts = execution::testing::numberFromEnvironment("ISOLINE_FUZZ_SEED_PARTS", 1);
    auto const part = execution::testing::numberFromEnvironment("ISOLINE_FUZZ_SEED_PART", 0);
    REQUIRE(part < parts);
    auto taken = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, seeds))
        if (index % parts == part)
            taken.push_back(index);
    return taken;
}

} // namespace

TEST_CASE("ModuleGenerator.canonicalizeLeavesNoNaNPayloads")
{
    // NanPolicy::Canonicalize: every NaN that reaches a sink has bits every engine agrees on. A NaN an
    // operation made is canonicalized there; one a constant, a load or an argument holds is bit-exact in
    // every engine and stays as it is. The reference observes NaNs of both kinds in results and globals, of
    // modules in the compiled engine's mode, which lane 2 fuzzes. Each module runs within the fuzz target's
    // work budget (differential::laneLimitsFor()), so that a module that loops ends in StepLimitExceeded as
    // it would there.
    auto const limits = GeneratorLimits { .nans = fuzz::NanPolicy::Canonicalize };
    auto canonicalNans = uint64_t { 0 };
    auto exactNans = uint64_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, SeedCount))
    {
        auto const module = generateModule(entropyOf(index), limits, GeneratorMode::Compiled);
        auto const loaded = differential::loadForComparison(module);
        REQUIRE(loaded.has_value());
        auto const reference = runnerWithinBudget({ differential::referenceParticipant() }, **loaded);
        for (auto const& observation: reference.observe(*loaded, differential::seedBytes(index)))
        {
            REQUIRE(observation.observation.has_value());
            auto calls = observation.observation->calls;
            calls.push_back(observation.observation->instantiated);
            for (auto const& call: calls)
            {
                auto values = call.globals;
                if (auto const* results = std::get_if<std::vector<runtime::Value>>(&call.outcome))
                    values.insert(values.end(), results->begin(), results->end());
                for (auto const& value: values)
                {
                    if (!isNanValue(value))
                        continue;
                    if (nonCanonicalNan(value))
                        ++exactNans;
                    else
                        ++canonicalNans;
                }
            }
        }
    }
    // Not vacuous: NaNs reach the sinks, canonical ones and the bit-exact payloads of constants and
    // arguments.
    CHECK(canonicalNans > 0);
    CHECK(exactNans > 0);
}

TEST_CASE("ModuleGenerator.canonicalizedModulesAgreeExactlyInLane2")
{
    // Where the host runs compiled code, the compiled engine's Production code, which leaves an operation's
    // NaN as the CPU made it, agrees exactly with the reference on every observable (results, globals,
    // memory, the host's arguments) of the modules canonicalizeLeavesNoNaNPayloads observes: lane 2's exact
    // comparison, within the same work budget. A case of its own, as it compiles every module, and split into
    // ctest entries by seed (seedsOfThisEntry()), which together compare every one. The reference computes
    // each relaxed SIMD operator's choice of that code (P5b Decision D14), as lane 2 compares it.
    if (!differential::hasCompiledEngine())
        return;
    auto const limits = GeneratorLimits { .nans = fuzz::NanPolicy::Canonicalize };
    constexpr auto CompiledSeeds = uint32_t { 1'000 };
    auto const participants = std::vector<differential::Participant> {
        differential::referenceParticipant(differential::compiledRelaxedPolicy()),
        differential::compiledParticipant(runtime::ExecutionMode::Production,
                                          execution::HostCpuFeatureProbe {}.features())
    };
    for (auto const index: seedsOfThisEntry(CompiledSeeds))
    {
        auto const module = generateModule(entropyOf(index), limits, GeneratorMode::Compiled);
        auto const loaded = differential::loadForComparison(module);
        REQUIRE(loaded.has_value());
        auto const lane2 = runnerWithinBudget(participants, **loaded);
        auto const seed = differential::seedBytes(index);
        auto const outcome =
            lane2.compare(module, seed, lane2.observe(*loaded, seed), differential::ModuleNans::Canonical);
        if (!outcome)
            UNSCOPED_INFO("entropy " << index << ": " << outcome.error().participant << " in "
                                     << outcome.error().field << "\n  expected " << outcome.error().expected
                                     << "\n  actual   " << outcome.error().actual);
        REQUIRE(outcome.has_value());
        CHECK(*outcome == differential::Verdict::Agree);
    }
}

namespace
{

/// The operations that may make a NaN of an engine's bits (P5 Decision "NaNs and determinism"), as the test's
/// own list: the generator's NanEffects table is checked against it, not read from it.
constexpr auto NanProducing = [] {
    using enum binary::Opcode;
    return std::to_array<binary::Opcode>({
        F32Add,   F32Sub,   F32Mul,     F32Div,   F32Sqrt,  F32Min,     F32Max,       F32Ceil,
        F32Floor, F32Trunc, F32Nearest, F64Add,   F64Sub,   F64Mul,     F64Div,       F64Sqrt,
        F64Min,   F64Max,   F64Ceil,    F64Floor, F64Trunc, F64Nearest, F32DemoteF64, F64PromoteF32,
    });
}();

/// The instructions that observe the float on top of the stack: what a NaN-producing operation's result must
/// not reach without canonicalization.
constexpr auto TopSinks = [] {
    using enum binary::Opcode;
    return std::to_array<binary::Opcode>({
        F32Store,
        F64Store,
        GlobalSet,
        LocalSet,
        LocalTee,
        Return,
        Call,
        I32ReinterpretF32,
        I64ReinterpretF64,
        F32Copysign,
        F64Copysign,
    });
}();

/// Whether @p sink, an instruction of TopSinks in @p function, takes a float from the top of the stack: a
/// call whose last parameter is one, a return of a function whose last result is one, a set of a float
/// variable.
[[nodiscard]] bool takesAFloatOnTop(binary::Module const& module,
                                    binary::Function const& function,
                                    binary::Instruction const& sink)
{
    auto const isFloat = [](binary::ValueType const& type) {
        return type.kind == binary::ValueKind::F32 || type.kind == binary::ValueKind::F64;
    };
    auto const lastIsFloat = [&](std::span<binary::ValueType const> types) {
        return !types.empty() && isFloat(types.back());
    };
    using enum binary::Opcode;
    switch (sink.opcode)
    {
        case Call: {
            // Every import of a generated module is a function: they precede the defined ones.
            auto const imported = static_cast<uint32_t>(module.imports.size());
            auto const typeIndex =
                sink.a < imported ? module.imports[sink.a].typeIndex : module.functions[sink.a - imported];
            return lastIsFloat(module.funcType(typeIndex).params);
        }
        case Return: return lastIsFloat(module.funcType(function.typeIndex).results);
        case LocalSet:
        case LocalTee: {
            auto locals = module.funcType(function.typeIndex).params;
            for (auto const& run: function.locals)
                locals.insert(locals.end(), run.count, run.type);
            return isFloat(locals[sink.a]);
        }
        case GlobalSet: return isFloat(module.globals[sink.a].type.type);
        default: return true;
    }
}

} // namespace

TEST_CASE("ModuleGenerator.canonicalizesBeforeEverySink")
{
    // Under NanPolicy::Canonicalize no NaN-producing operation's result goes straight into an instruction
    // that observes it (a store, a variable's set, a call, a return, a reinterpretation, copysign's sign) or
    // out of the function at its end; while an operation feeds another operation, and a load an operation,
    // unwrapped. CMake splits the seeds over ctest entries (seedsOfThisEntry()); each entry still checks
    // that its share is not vacuous.
    // The default caps, and short bodies, which close on their results far more often.
    auto const limitRows = std::to_array<GeneratorLimits>({
        GeneratorLimits { .nans = fuzz::NanPolicy::Canonicalize },
        GeneratorLimits { .maxFunctions = 8,
                          .maxBodyInstructions = 12,
                          .maxNesting = 2,
                          .nans = fuzz::NanPolicy::Canonicalize },
    });
    auto operationIntoOperation = uint64_t { 0 };
    auto canonicalizedSinks = uint64_t { 0 };
    for (auto const& limits: limitRows)
        for (auto const index: seedsOfThisEntry(SeedCount))
        {
            auto const module = generateModule(entropyOf(index), limits, GeneratorMode::Compiled);
            auto const validated = loaded(module, index);
            auto const& decoded = validated->module();
            for (auto const& function: decoded.code)
            {
                auto const& body = function.body;
                auto const produces = [](binary::Opcode opcode) {
                    return std::ranges::find(NanProducing, opcode) != NanProducing.end();
                };
                for (auto const at: std::views::iota(std::size_t { 1 }, body.size()))
                {
                    auto const previous = body[at - 1].opcode;
                    auto const current = body[at].opcode;
                    auto const isFunctionEnd =
                        at + 1 == body.size() && !decoded.funcType(function.typeIndex).results.empty();
                    // The canonicalization itself begins with a local.tee before the canonical NaN's
                    // constant.
                    auto const beginsCanonicalization =
                        current == binary::Opcode::LocalTee && at + 1 < body.size()
                        && (body[at + 1].opcode == binary::Opcode::F32Const
                            || body[at + 1].opcode == binary::Opcode::F64Const)
                        && (body[at + 1].c == numerics::CanonicalNanF32
                            || body[at + 1].c == numerics::CanonicalNanF64);
                    if (produces(previous) && !beginsCanonicalization
                        && ((std::ranges::find(TopSinks, current) != TopSinks.end()
                             && takesAFloatOnTop(decoded, function, body[at]))
                            || isFunctionEnd))
                    {
                        UNSCOPED_INFO("entropy " << index << ": " << binary::opcodeInfo(previous).text
                                                 << " into " << binary::opcodeInfo(current).text);
                        CHECK(false);
                    }
                    operationIntoOperation += produces(previous) && produces(current) ? 1 : 0;
                    canonicalizedSinks += previous == binary::Opcode::LocalTee && at >= 2
                                                  && body[at - 2].opcode == binary::Opcode::Select
                                                  && std::ranges::find(TopSinks, current) != TopSinks.end()
                                              ? 1
                                              : 0;
                }
            }
        }
    // Not vacuous: operations still feed operations, and sinks are reached through the canonicalization.
    CHECK(operationIntoOperation > 0);
    CHECK(canonicalizedSinks > 0);
}

TEST_CASE("ModuleGenerator.canonicalizedModulesKeepTheMemoryOperandRows")
{
    // Canonicalizing at the sinks alone leaves a load feeding a float operation: lane 2's modules select
    // x86-64's memory-operand float rows, which canonicalizing every float made would never reach. Compiling
    // is the cost, so the case stops at the first seed by which every row was selected (the first few dozen
    // reach them all); Seeds bounds the search, so a generator that stops reaching a row still fails.
    using compiler::x86_64::SelectionRowId;
    constexpr auto Rows = std::to_array<SelectionRowId>({
        SelectionRowId::F32AddMemory,
        SelectionRowId::F32SubMemory,
        SelectionRowId::F32MulMemory,
        SelectionRowId::F32DivMemory,
        SelectionRowId::F64AddMemory,
        SelectionRowId::F64SubMemory,
        SelectionRowId::F64MulMemory,
        SelectionRowId::F64DivMemory,
    });
    constexpr auto Seeds = uint32_t { 2'000 };
    auto const target = countingTarget();
    auto const limits = GeneratorLimits { .nans = fuzz::NanPolicy::Canonicalize };
    auto const everyRowSelected = [&] {
        return std::ranges::all_of(Rows,
                                   [&](SelectionRowId row) { return target->statistics().hitsOf(row) > 0; });
    };
    for (auto const index: std::views::iota(uint32_t { 0 }, Seeds))
    {
        if (everyRowSelected())
            break;
        auto const module = generateModule(entropyOf(index), limits, GeneratorMode::Compiled);
        auto const validated = loaded(module, index);
        auto arena = runtime::CountingArena { uint64_t { 256 } << 20, *std::pmr::new_delete_resource() };
        auto const cancellation = compiler::CompileCancellation {};
        auto const compiler =
            compiler::Compiler { compiler::CompileConfig { target->description(),
                                                           runtime::ExecutionMode::Production },
                                 *target,
                                 arena,
                                 cancellation };
        auto const compiled = compiler.compile(*validated);
        if (!compiled)
            UNSCOPED_INFO("entropy " << index << ": " << compiler::describe(compiled.error()));
        REQUIRE(compiled.has_value());
    }
    for (auto const row: Rows)
    {
        INFO(compiler::x86_64::nameOf(row));
        CHECK(target->statistics().hitsOf(row) > 0);
    }
}

/// The GC instructions no generated module writes yet: GarbageCollectionProgram, which writes every GC body,
/// draws array.new_data of the passive data segment, but none of the other segment-sourced array
/// instructions. Each is a row the generator is short of, so that adding it to the writer is removing it
/// here.
constexpr auto UngeneratedGcRows = std::to_array<binary::Opcode>(
    { binary::Opcode::ArrayNewElem, binary::Opcode::ArrayInitData, binary::Opcode::ArrayInitElem });

TEST_CASE("ModuleGenerator.compiledModeCompiles")
{
    // GeneratorMode::Compiled stays within the compiled engine's features, so the compiler refuses none of
    // its modules for a deferred feature, and it still writes every instruction those features decode, but
    // UngeneratedGcRows (GC's since P20b compiles it).
    auto missingRows = std::set<binary::Opcode> {};
    for (auto const& row: binary::OpcodeTable)
        if (fuzz::CompiledGeneratorFeatures.includes(row.required)
            && !std::ranges::contains(UngeneratedGcRows, row.opcode))
            missingRows.insert(row.opcode);
    for (auto const index: std::views::iota(uint32_t { 0 }, SeedCount))
    {
        auto const module = generateModule(entropyOf(index), GeneratorLimits {}, GeneratorMode::Compiled);
        auto const validated = loaded(module, index);
        // On every target: since #175 each architecture stages its features of its own (moduleFeatures()).
        for (auto const target:
             { compiler::machine::Architecture::X64, compiler::machine::Architecture::Arm64 })
        {
            auto const checked = compiler::checkModule(*validated, target);
            if (!checked)
                UNSCOPED_INFO("entropy " << index << ": " << compiler::describe(checked.error()));
            REQUIRE(checked.has_value());
        }
        for (auto const& function: validated->module().code)
            for (auto const& instruction: function.body)
                missingRows.erase(instruction.opcode);
    }
    for (auto const opcode: missingRows)
        UNSCOPED_INFO("never generated: " << binary::opcodeInfo(opcode).text);
    CHECK(missingRows.empty());
    // Its features lack every deferred one and keep the rest.
    for (auto const& row: compiler::CompilerFeatureTable)
        if (fuzz::GeneratorFeatures.has(row.feature))
            CHECK(fuzz::CompiledGeneratorFeatures.has(row.feature)
                  == (row.support == compiler::CompilerSupport::Compiled));
}

namespace
{

/// What an AccessEdges::Biased module's accesses reach, counted over its bodies' instructions.
struct EdgeTally
{
    uint64_t guardOffsets = 0; ///< Accesses at offset guard − size or guard, of a published layout's guard.
    uint64_t wrappedWords = 0; ///< i32.wrap_i64 of an i64.or with an i64.const whose upper word is not zero.
    uint64_t lastAccesses =
        0; ///< Loads whose address plus offset is the memory's end, at run time, less size.
    uint64_t straddlings =
        0;             ///< Loads of more than a byte whose address plus offset is the end less size − 1.
    uint64_t ends = 0; ///< Loads whose address plus offset is the memory's end.
    uint64_t addressTops = 0; ///< memory.size | −1: all ones, opaque.
    /// End-relative loads whose subtrahend exceeds the memory's initial bytes: an address that wraps below 0
    /// (a guard-sized offset subtracted), no edge at all.
    uint64_t wrapping = 0;
};

/// The digest ModuleGenerator.rareEdgesGenerateAsBefore pins: of the generator's modules before the edge
/// seeds were added (AccessEdges), its GeneratorMode::Compiled modules within RareEdgesFeatures.
constexpr auto RareEdgesDigest = uint64_t { 0x0FF8'9BE6'F4B3'937C };

/// The features RareEdgesDigest's GeneratorMode::Compiled modules draw from
/// (GeneratorLimits::compiledFeatures): the set it was pinned under, spelled out, and not the live
/// CompiledGeneratorFeatures, which follows the compiler's feature table, so that no row's flip changes the
/// digest (P5CompiledGeneratorFeatures).
constexpr auto RareEdgesFeatures = FeatureSet::none()
                                       .with(Feature::SignExtension)
                                       .with(Feature::NonTrappingFloatToInt)
                                       .with(Feature::MultiValue)
                                       .with(Feature::ReferenceTypes)
                                       .with(Feature::BulkMemory)
                                       .with(Feature::ExtendedConst)
                                       .with(Feature::MultiMemory)
                                       .with(Feature::Memory64)
                                       .with(Feature::BranchHinting)
                                       .with(Feature::Annotations)
                                       .with(Feature::CustomPageSizes);
static_assert(RareEdgesFeatures == fuzz::P5CompiledGeneratorFeatures);

/// The seeds RareEdgesDigest is of.
constexpr auto RareEdgesSeeds = uint32_t { 300 };

/// The digests of @p mode's modules of the first RareEdgesSeeds entropies under @p limits, little-endian.
[[nodiscard]] std::vector<std::byte> modeDigests(GeneratorMode mode, GeneratorLimits const& limits)
{
    auto digests = std::vector<std::byte> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, RareEdgesSeeds))
    {
        auto const digest = differential::memoryDigest(generateModule(entropyOf(index), limits, mode));
        for (auto const shift: std::views::iota(0U, 8U))
            digests.push_back(static_cast<std::byte>((digest >> (8U * shift)) & 0xFFU));
    }
    return digests;
}

/// What RareEdgesDigest is of: the modules of the first RareEdgesSeeds entropies in every mode, the compiled
/// mode's within @p compiledFeatures (RareEdgesFeatures, for the pinned digest). The other modes' digests,
/// which follow no feature set a test names, are made once.
[[nodiscard]] uint64_t rareEdgesDigestOf(FeatureSet compiledFeatures)
{
    static auto const fixedModes = [] {
        auto digests = modeDigests(GeneratorMode::Harness, GeneratorLimits {});
        std::ranges::copy(modeDigests(GeneratorMode::Oracle, GeneratorLimits {}),
                          std::back_inserter(digests));
        return digests;
    }();
    auto digests = fixedModes;
    std::ranges::copy(
        modeDigests(GeneratorMode::Compiled, GeneratorLimits { .compiledFeatures = compiledFeatures }),
        std::back_inserter(digests));
    return differential::memoryDigest(digests);
}

/// One flip of P5b's gate tasks: the rows it turns Compiled (Tasks 9, 17 and 28).
struct TableFlip
{
    std::string_view name;
    std::vector<Feature> features;
};

/// The flips P5b's gate tasks make, each its own: those that turn GeneratorMode::Compiled's candidates over.
[[nodiscard]] std::vector<TableFlip> gateFlips()
{
    return {
        { .name = "tail calls", .features = { Feature::TailCall } },
        { .name = "typed function references", .features = { Feature::TypedFunctionReferences } },
        { .name = "wide arithmetic", .features = { Feature::WideArithmetic } },
        { .name = "exception handling", .features = { Feature::ExceptionHandling } },
        { .name = "vectors", .features = { Feature::Simd, Feature::RelaxedSimd } },
    };
}

/// A test-local copy of the compiler's feature table with @p flip's rows Compiled, on every target.
[[nodiscard]] std::array<compiler::CompilerFeatureRow, FeatureCount> flippedTable(TableFlip const& flip)
{
    auto table = compiler::CompilerFeatureTable;
    for (auto const feature: flip.features)
    {
        auto& row = table[static_cast<std::size_t>(feature)];
        row.support = compiler::CompilerSupport::Compiled;
        row.lowered = compiler::EveryTarget;
    }
    return table;
}

/// Whether @p call trapped out of bounds of a memory.
[[nodiscard]] bool isOutOfBounds(differential::Observation const& call)
{
    auto const* abrupt = std::get_if<runtime::Abrupt>(&call.outcome);
    if (abrupt == nullptr)
        return false;
    auto const* trap = std::get_if<runtime::Trap>(abrupt);
    return trap != nullptr && trap->code == runtime::TrapCode::OutOfBoundsMemoryAccess;
}

/// The edges @p module's bodies reach.
void tallyEdges(validate::ValidatedModule const& module, EdgeTally& tally)
{
    using enum binary::Opcode;
    auto const isConstant = [](binary::Instruction const& instruction) {
        return instruction.opcode == I32Const || instruction.opcode == I64Const;
    };
    for (auto const& function: module.module().code)
    {
        auto const body = std::span { function.body };
        auto const opcodeAt = [&](std::size_t index, std::size_t back) {
            return index >= back ? std::optional { body[index - back].opcode } : std::nullopt;
        };
        for (auto const [index, instruction]: core::views::enumerate(body))
        {
            auto const at = static_cast<std::size_t>(index);
            if (auto const* access = binary::memoryAccessOf(instruction.opcode))
            {
                for (auto const& layout: runtime::MemoryLayoutTable)
                    if (instruction.c == layout.guardBytes
                        || instruction.c == layout.guardBytes - access->width)
                    {
                        ++tally.guardOffsets;
                        break;
                    }
                // A load right after its address: memory.size, its page size's log2, a shift, the bytes
                // below the end, and a subtraction.
                auto const isEndRelative = opcodeAt(at, 1) == I32Sub && at >= 5 && isConstant(body[at - 2])
                                           && opcodeAt(at, 3) == I32Shl && opcodeAt(at, 5) == MemorySize;
                if (access->access == binary::MemoryAccessKind::Load && isEndRelative)
                {
                    auto const below = static_cast<uint32_t>(body[at - 2].c);
                    auto const offset = instruction.c;
                    auto const& memory = module.module().memories[instruction.b];
                    if (below > (memory.limits.min << memory.pageSizeLog2))
                        ++tally.wrapping;
                    if (below == offset + access->width)
                        ++tally.lastAccesses;
                    else if (access->width > 1 && below == offset + access->width - 1)
                        ++tally.straddlings;
                    else if (below == offset)
                        ++tally.ends;
                }
            }
            if (instruction.opcode == I32WrapI64 && opcodeAt(at, 1) == I64Or && at >= 2
                && body[at - 2].opcode == I64Const && (body[at - 2].c >> 32U) != 0)
                ++tally.wrappedWords;
            if (instruction.opcode == I32Or && at >= 2 && opcodeAt(at, 2) == MemorySize
                && body[at - 1].opcode == I32Const && static_cast<uint32_t>(body[at - 1].c) == 0xFFFF'FFFFU)
                ++tally.addressTops;
        }
    }
}

} // namespace

TEST_CASE("ModuleGenerator.rareEdgesGenerateAsBefore")
{
    // AccessEdges::Rare draws exactly what the generator drew before the edge seeds: every committed input
    // (tests/fuzz/regressions/differential) still generates the module it was found with. The digest is of
    // the modules of the first seeds in every mode, from before the edge seeds were added, the compiled
    // mode's within the set it was pinned under: no row's flip in the compiler's feature table changes it.
    CHECK(rareEdgesDigestOf(RareEdgesFeatures) == RareEdgesDigest);
}

TEST_CASE("ModuleGenerator.pinnedFeaturesIgnoreTableFlips")
{
    // Each of P5b's gate flips, made in a test-local copy of the compiler's feature table, changes the live
    // set GeneratorMode::Compiled would draw from, and with it the pinned digest: the digest test fails the
    // moment it reads the live table again (its mutation). Generated within the set it names, the digest is
    // what it was, whatever the table says.
    for (auto const& flip: gateFlips())
    {
        INFO(flip.name);
        auto const table = flippedTable(flip);
        auto const flipped = fuzz::compiledGeneratorFeaturesOf(table);
        CHECK(flipped != RareEdgesFeatures);
        CHECK(rareEdgesDigestOf(flipped) != RareEdgesDigest);
    }
    // The live table is one more: today's flips leave the pinned set as it is.
    CHECK(fuzz::compiledGeneratorFeaturesOf(compiler::CompilerFeatureTable)
          == fuzz::CompiledGeneratorFeatures);
    CHECK(rareEdgesDigestOf(RareEdgesFeatures) == RareEdgesDigest);
}

TEST_CASE("ModuleGenerator.compiledFeaturesNameTheCompiledModesSet")
{
    // GeneratorLimits::compiledFeatures is what GeneratorMode::Compiled draws from, and the other modes
    // ignore it: their GeneratorFeatures follow no table. A set without wide arithmetic never writes its
    // instructions.
    auto const narrow = GeneratorLimits { .compiledFeatures = RareEdgesFeatures };
    auto const wide = GeneratorLimits { .compiledFeatures = RareEdgesFeatures.with(Feature::WideArithmetic) };
    constexpr auto Seeds = uint32_t { 100 };
    auto differs = false;
    auto wideInstructions = 0;
    for (auto const index: std::views::iota(uint32_t { 0 }, Seeds))
    {
        for (auto const mode: { GeneratorMode::Harness, GeneratorMode::Oracle })
            CHECK(generateModule(entropyOf(index), narrow, mode)
                  == generateModule(entropyOf(index), wide, mode));
        auto const module = generateModule(entropyOf(index), narrow, GeneratorMode::Compiled);
        differs = differs || module != generateModule(entropyOf(index), wide, GeneratorMode::Compiled);
        auto const validated = loaded(module, index);
        for (auto const& function: validated->module().code)
            for (auto const& instruction: function.body)
                if (binary::opcodeInfo(instruction.opcode).required.has(Feature::WideArithmetic))
                    ++wideInstructions;
    }
    CHECK(differs);
    CHECK(wideInstructions == 0);
}

TEST_CASE("ModuleGenerator.biasedAccessesReachEveryEdge")
{
    // AccessEdges::Biased modules validate, and their accesses reach every edge seed, each computed from
    // memory.size at run time (the address plus the access's offset the edge exactly), far more often than
    // the default's.
    constexpr auto Seeds = uint32_t { 500 };
    auto biased = EdgeTally {};
    auto rare = EdgeTally {};
    auto const biasedLimits = GeneratorLimits { .accessEdges = fuzz::AccessEdges::Biased };
    for (auto const index: std::views::iota(uint32_t { 0 }, Seeds))
    {
        for (auto const mode: { GeneratorMode::Harness, GeneratorMode::Compiled })
        {
            tallyEdges(*loaded(generateModule(entropyOf(index), biasedLimits, mode), index), biased);
            tallyEdges(*loaded(generateModule(entropyOf(index), GeneratorLimits {}, mode), index), rare);
        }
    }
    UNSCOPED_INFO("biased: " << biased.guardOffsets << " guard offsets, " << biased.wrappedWords
                             << " wrapped words, " << biased.lastAccesses << " last accesses, "
                             << biased.straddlings << " straddlings, " << biased.ends << " ends, "
                             << biased.addressTops << " address tops; rare: " << rare.wrappedWords
                             << " wrapped words, " << rare.ends << " ends, " << rare.addressTops
                             << " address tops");
    // The guard's offsets only there; each edge, computed at run time, far more often (the default makes a
    // pattern now and then of any values).
    CHECK(biased.guardOffsets > 0);
    CHECK(rare.guardOffsets == 0);
    // No end-relative address wraps: a guard-sized offset is not subtracted from the end.
    CHECK(biased.wrapping == 0);
    auto const farMoreOften = [](uint64_t biasedCount, uint64_t rareCount) {
        return biasedCount > 4 * std::max(rareCount, uint64_t { 1 });
    };
    CHECK(farMoreOften(biased.wrappedWords, rare.wrappedWords));
    CHECK(farMoreOften(biased.lastAccesses, rare.lastAccesses));
    CHECK(farMoreOften(biased.straddlings, rare.straddlings));
    CHECK(farMoreOften(biased.ends, rare.ends));
    CHECK(farMoreOften(biased.addressTops, rare.addressTops));
}

TEST_CASE("Differential.guardOutOfBoundsAgrees", "[guardpages]")
{
    // 1'000 compiled-mode modules of AccessEdges::Biased, in both lanes, on the reference, the compiled
    // engine checking explicitly, and on guard pages on each published layout (spec §7): every out-of-bounds
    // access traps alike, with the same steps and the same memory, whether its fault or its explicit check
    // catches it. A guard-page access whose fault the handler does not know chains, and the test dies of
    // SIGSEGV; and each layout's code faults in each lane (FaultHandlerAccess::convertedFaults()), so that
    // its traps are known to come from its faults, not from explicit checks.
    if (!differential::hasCompiledEngine())
        SKIP("this host runs no compiled code");
    execution::testing::requireGuardPageCode();
    constexpr auto Seeds = uint32_t { 1'000 };
    auto const shards = execution::testing::numberFromEnvironment("ISOLINE_GUARD_SEED_SHARDS", 1);
    auto const shard = execution::testing::numberFromEnvironment("ISOLINE_GUARD_SEED_SHARD", 0);
    REQUIRE(shard < shards);
    auto const isInShard = [&](uint32_t index) {
        return index % shards == shard;
    };
    auto const shardSeeds =
        static_cast<uint64_t>(std::ranges::count_if(std::views::iota(uint32_t { 0 }, Seeds), isInShard));
    auto const features = execution::HostCpuFeatureProbe {}.features();
    auto trapped = std::array<uint64_t, 2> {};
    auto ran = std::array<uint64_t, 2> {};
    for (auto const& row: fuzz::DifferentialLanes)
    {
        auto const mode = differential::modeOf(row.lane);
        // Lane 2's reference computes the relaxed choices of the compiled engine's Production code (P5b
        // Decision D14); lane 1's the deterministic profile, as Deterministic code does.
        auto const relaxed = row.lane == differential::Lane::Production
                                 ? differential::compiledRelaxedPolicy()
                                 : numerics::RelaxedChoicePolicy::deterministic();
        auto participants = std::vector { differential::referenceParticipant(relaxed),
                                          differential::compiledParticipant(mode, features) };
        auto faults = std::vector<std::shared_ptr<std::atomic<uint64_t>>> {};
        for (auto const& layout: runtime::MemoryLayoutTable)
        {
            faults.push_back(std::make_shared<std::atomic<uint64_t>>(0));
            participants.push_back(differential::countingConvertedFaults(
                differential::compiledGuardParticipant(mode, features, layout.row), faults.back()));
        }
        // Without the tail of thousands of empty functions (as WriteSeeds.cpp's seeds): it holds no access,
        // so no fault site, and compiled once per participant it made a few seeds most of the test's time.
        auto const limits = GeneratorLimits { .maxExtraFunctions = 0,
                                              .nans = row.nans,
                                              .accessEdges = fuzz::AccessEdges::Biased };
        auto const nans = row.nans == fuzz::NanPolicy::Canonicalize ? differential::ModuleNans::Canonical
                                                                    : differential::ModuleNans::Arbitrary;
        for (auto const index: std::views::iota(uint32_t { 0 }, Seeds) | std::views::filter(isInShard))
        {
            auto const module = generateModule(entropyOf(index), limits, GeneratorMode::Compiled);
            auto const seed = differential::seedBytes(index);
            auto const runner = differential::DifferentialRunner { participants,
                                                                   row.lane,
                                                                   differential::fuzzLimitsFor(module),
                                                                   differential::interruptionFor(seed) };
            auto const observations = runner.observe(module, seed);
            REQUIRE(observations.has_value());
            auto const verdict = runner.compare(module, seed, *observations, nans);
            if (!verdict)
                FAIL(std::format("entropy {} in {}: {} diverges in {}: expected {}, got {}",
                                 index,
                                 differential::nameOf(row.lane),
                                 verdict.error().participant,
                                 verdict.error().field,
                                 verdict.error().expected,
                                 verdict.error().actual));
            if (*verdict == differential::Verdict::Inconclusive)
                continue;
            ++ran[std::to_underlying(row.lane)];
            auto const& reference = observations->front().observation;
            REQUIRE(reference.has_value());
            if (std::ranges::any_of(reference->calls, isOutOfBounds))
                ++trapped[std::to_underlying(row.lane)];
        }
        for (auto const [index, layout]: core::views::enumerate(runtime::MemoryLayoutTable))
        {
            INFO(differential::nameOf(row.lane)
                 << " on " << layout.name << ": " << faults[index]->load() << " faults converted");
            CHECK(faults[index]->load() > 0);
        }
    }
    UNSCOPED_INFO("lane 1: " << ran[0] << " ran, " << trapped[0] << " trapped out of bounds; lane 2: "
                             << ran[1] << " ran, " << trapped[1] << " trapped out of bounds");
    // Every module is within the compiled features, and the edges make a good share of them trap.
    for (auto const lane: differential::EveryLane)
    {
        CHECK(ran[std::to_underlying(lane)] == shardSeeds);
        CHECK(trapped[std::to_underlying(lane)] * 4 > shardSeeds);
    }
}

namespace
{

/// The relaxed SIMD operators @p module's code holds, each by how many times.
[[nodiscard]] std::map<binary::Opcode, uint64_t> relaxedOperatorsOf(binary::Module const& module)
{
    auto operators = std::map<binary::Opcode, uint64_t> {};
    for (auto const& function: module.code)
        for (auto const& instruction: function.body)
            if (numerics::isRelaxed(instruction.opcode))
                ++operators[instruction.opcode];
    return operators;
}

/// Seed @p seed's policy: each relaxed operator at a choice that turns with the seed and the operator, so
/// that the seeds together give every operator each of its choices.
[[nodiscard]] numerics::RelaxedChoicePolicy rotatedPolicy(uint32_t seed)
{
    auto policy = numerics::RelaxedChoicePolicy::wasmtimeDeterministic();
    for (auto const index: std::views::iota(std::size_t { 0 }, numerics::RelaxedOpcodeCount))
    {
        auto const opcode =
            static_cast<binary::Opcode>(static_cast<std::size_t>(numerics::FirstRelaxedOpcode) + index);
        auto const count = numerics::relaxedChoiceCount(opcode);
        if (count > 1)
            policy = policy.with(opcode, static_cast<uint8_t>(1 + ((seed + index) % (count - 1))));
    }
    return policy;
}

/// What relaxedRun() found of one seed's module.
struct RelaxedRun
{
    std::map<binary::Opcode, uint64_t> operators; ///< Its relaxed operators, each by how many times.
    /// How the two references compare on it; none when it holds no relaxed operator.
    std::optional<std::expected<differential::Verdict, differential::Divergence>> verdict;
};

/// How seed @p index's module, generated under @p limits, compares between the reference at choice 0
/// (RelaxedChoicePolicy::wasmtimeDeterministic()) and at rotatedPolicy()'s choices, exactly.
[[nodiscard]] RelaxedRun relaxedRun(uint32_t index, GeneratorLimits const& limits)
{
    auto const module = generateModule(entropyOf(index), limits, GeneratorMode::Harness);
    auto const loaded = differential::loadForComparison(module);
    REQUIRE(loaded.has_value());
    auto run = RelaxedRun { .operators = relaxedOperatorsOf((*loaded)->module()), .verdict = std::nullopt };
    if (run.operators.empty())
        return run;
    // The rotated reference is compared with the first at the first's choices (Participant::relaxed): whether
    // they agree is the question, not a difference the runner expects.
    auto rotated = differential::referenceParticipant(rotatedPolicy(index));
    rotated.name = "reference.rotated";
    rotated.relaxed = numerics::RelaxedChoicePolicy::wasmtimeDeterministic();
    auto participants = std::vector<differential::Participant> {
        differential::referenceParticipant(numerics::RelaxedChoicePolicy::wasmtimeDeterministic()),
        std::move(rotated),
    };
    auto const budget =
        differential::laneLimitsFor(**loaded, participants, differential::thisBuild().slowdown);
    auto const runner =
        differential::DifferentialRunner { std::move(participants),
                                           differential::Lane::Deterministic,
                                           budget,
                                           {},
                                           differential::ObserverPlan { .observedOneIn = 0 } };
    auto const seed = differential::seedBytes(index);
    run.verdict =
        runner.compare(module, seed, runner.observe(*loaded, seed), differential::ModuleNans::Arbitrary);
    return run;
}

} // namespace

TEST_CASE("ModuleGenerator.unambiguousRelaxedOperandsHaveOneResult")
{
    // Under RelaxedOperands::Unambiguous a relaxed operator's operands are ones its choices agree on, so a
    // module observes the same whichever choice each operator computes: what a participant whose choices are
    // not Isoline's is compared on. Each seed runs the reference at choice 0 and in a policy of other
    // choices (rotatedPolicy()), and they agree exactly. Not vacuous: every relaxed operator, each with its
    // own conditioning, is reached in this entry's share of the seeds, and the same share under
    // RelaxedOperands::Any observes otherwise in some module, so the policies are reached. CMake splits the
    // seeds over ctest entries (seedsOfThisEntry()).
    auto const unambiguous = GeneratorLimits { .relaxedOperands = fuzz::RelaxedOperands::Unambiguous };
    auto conditioned = std::map<binary::Opcode, uint64_t> {};
    for (auto const index: seedsOfThisEntry(SeedCount))
    {
        auto const run = relaxedRun(index, unambiguous);
        if (!run.verdict)
            continue;
        for (auto const& [opcode, count]: run.operators)
            conditioned[opcode] += count;
        auto const& verdict = *run.verdict;
        if (!verdict.has_value())
            UNSCOPED_INFO("entropy " << index << ": " << verdict.error().field << "\n  expected "
                                     << verdict.error().expected << "\n  actual   "
                                     << verdict.error().actual);
        REQUIRE(verdict.has_value());
        CHECK(*verdict == differential::Verdict::Agree);
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, numerics::RelaxedOpcodeCount))
    {
        auto const opcode =
            static_cast<binary::Opcode>(static_cast<std::size_t>(numerics::FirstRelaxedOpcode) + index);
        INFO(binary::opcodeInfo(opcode).text);
        CHECK(conditioned[opcode] > 0);
    }
    // The first seed whose Any module observes otherwise is enough; the bound keeps a generator that never
    // reaches one failing. Each entry takes its share of the bound's seeds, as of the case's. About one Any
    // module in 500 observes otherwise (8 of the first 4'000 seeds, 2026-12-09, the last entry's first at
    // 2'539), so the bound gives each of the four entries one.
    constexpr auto AnySeeds = uint32_t { 4'000 };
    auto const any = GeneratorLimits { .relaxedOperands = fuzz::RelaxedOperands::Any };
    auto const differs = std::ranges::any_of(seedsOfThisEntry(AnySeeds), [&](uint32_t index) {
        auto const run = relaxedRun(index, any);
        return run.verdict && !run.verdict->has_value();
    });
    CHECK(differs);
}

namespace
{

/// The float lanes a vector operation that may make a NaN of an engine's bits makes them in: the test's own
/// list (D13's canonicalizeNanVector set), which the generator's table is checked against.
struct VectorNanRow
{
    binary::Opcode opcode;
    binary::Opcode equal; ///< The view's eq, which the canonicalization tests a lane by.
    uint64_t canonical;   ///< The view's canonical NaN, in every lane of a 64-bit half.
};

constexpr auto VectorNanProducing = [] {
    using enum binary::Opcode;
    constexpr auto F32 = uint64_t { 0x7FC0'0000'7FC0'0000 };
    constexpr auto F64 = numerics::CanonicalNanF64;
    return std::to_array<VectorNanRow>({
        { F32x4Ceil, F32x4Eq, F32 },        { F32x4Floor, F32x4Eq, F32 },
        { F32x4Trunc, F32x4Eq, F32 },       { F32x4Nearest, F32x4Eq, F32 },
        { F32x4Sqrt, F32x4Eq, F32 },        { F32x4Add, F32x4Eq, F32 },
        { F32x4Sub, F32x4Eq, F32 },         { F32x4Mul, F32x4Eq, F32 },
        { F32x4Div, F32x4Eq, F32 },         { F32x4Min, F32x4Eq, F32 },
        { F32x4Max, F32x4Eq, F32 },         { F32x4DemoteF64x2Zero, F32x4Eq, F32 },
        { F32x4RelaxedMadd, F32x4Eq, F32 }, { F32x4RelaxedNmadd, F32x4Eq, F32 },
        { F32x4RelaxedMin, F32x4Eq, F32 },  { F32x4RelaxedMax, F32x4Eq, F32 },
        { F64x2Ceil, F64x2Eq, F64 },        { F64x2Floor, F64x2Eq, F64 },
        { F64x2Trunc, F64x2Eq, F64 },       { F64x2Nearest, F64x2Eq, F64 },
        { F64x2Sqrt, F64x2Eq, F64 },        { F64x2Add, F64x2Eq, F64 },
        { F64x2Sub, F64x2Eq, F64 },         { F64x2Mul, F64x2Eq, F64 },
        { F64x2Div, F64x2Eq, F64 },         { F64x2Min, F64x2Eq, F64 },
        { F64x2Max, F64x2Eq, F64 },         { F64x2PromoteLowF32x4, F64x2Eq, F64 },
        { F64x2RelaxedMadd, F64x2Eq, F64 }, { F64x2RelaxedNmadd, F64x2Eq, F64 },
        { F64x2RelaxedMin, F64x2Eq, F64 },  { F64x2RelaxedMax, F64x2Eq, F64 },
    });
}();

/// The vector instructions that take a float scalar's bits into a vector: the scalar is a sink.
constexpr auto ScalarIntoVector = std::to_array<binary::Opcode>({
    binary::Opcode::F32x4Splat,
    binary::Opcode::F64x2Splat,
    binary::Opcode::F32x4ReplaceLane,
    binary::Opcode::F64x2ReplaceLane,
});

} // namespace

TEST_CASE("ModuleGenerator.canonicalizeCoversVectorLanes")
{
    // NanPolicy::Canonicalize covers vectors too (D21): a vector operation that may make a NaN of an engine's
    // bits is followed at once by the vector canonicalization in its own lanes' view, `local.tee s;
    // v128.const <canonical NaN in every lane>; local.get s; local.get s; <view>.eq; v128.bitselect;
    // local.tee s`, as a vector's view is lost at its first bitwise, integer or control-flow use; and a float
    // scalar that may hold one is canonicalized before it goes into a vector (splat, replace_lane).
    auto const limits = GeneratorLimits { .nans = fuzz::NanPolicy::Canonicalize };
    auto canonicalized = std::map<binary::Opcode, uint64_t> {};
    auto scalarsIntoVectors = uint64_t { 0 };
    for (auto const index: seedsOfThisEntry(SeedCount))
    {
        auto const module = generateModule(entropyOf(index), limits, GeneratorMode::Harness);
        auto const validated = loaded(module, index);
        auto const& decoded = validated->module();
        for (auto const& function: decoded.code)
        {
            auto const& body = function.body;
            for (auto const at: std::views::iota(std::size_t { 0 }, body.size()))
            {
                auto const opcode = body[at].opcode;
                if (std::ranges::find(ScalarIntoVector, opcode) != ScalarIntoVector.end() && at > 0)
                {
                    auto const previous = body[at - 1].opcode;
                    if (std::ranges::find(NanProducing, previous) != NanProducing.end())
                    {
                        UNSCOPED_INFO("entropy " << index << ": " << binary::opcodeInfo(previous).text
                                                 << " into " << binary::opcodeInfo(opcode).text);
                        CHECK(false);
                    }
                    ++scalarsIntoVectors;
                }
                auto const row = std::ranges::find(VectorNanProducing, opcode, &VectorNanRow::opcode);
                if (row == VectorNanProducing.end())
                    continue;
                using enum binary::Opcode;
                auto const isCanonicalization = [&] {
                    if (at + 7 >= body.size())
                        return false;
                    auto const& scratch = body[at + 1];
                    auto const& constant = body[at + 2];
                    if (scratch.opcode != LocalTee || constant.opcode != V128Const)
                        return false;
                    auto const literal = binary::v128LiteralOf(decoded, constant);
                    auto bytes = std::array<std::byte, 16> {};
                    for (auto const lane: std::views::iota(std::size_t { 0 }, bytes.size()))
                        bytes.at(lane) = static_cast<std::byte>((row->canonical >> ((lane % 8) * 8)) & 0xFFU);
                    return std::ranges::equal(literal, bytes) && body[at + 3].opcode == LocalGet
                           && body[at + 3].a == scratch.a && body[at + 4].opcode == LocalGet
                           && body[at + 4].a == scratch.a && body[at + 5].opcode == row->equal
                           && body[at + 6].opcode == V128Bitselect && body[at + 7].opcode == LocalTee
                           && body[at + 7].a == scratch.a;
                }();
                if (!isCanonicalization)
                {
                    UNSCOPED_INFO("entropy " << index << ": " << binary::opcodeInfo(opcode).text
                                             << " is not canonicalized");
                    CHECK(false);
                }
                ++canonicalized[opcode];
            }
        }
    }
    // Not vacuous: every row is reached, and scalars go into vectors.
    for (auto const& row: VectorNanProducing)
    {
        INFO(binary::opcodeInfo(row.opcode).text);
        CHECK(canonicalized[row.opcode] > 0);
    }
    CHECK(scalarsIntoVectors > 0);
}

// ---------------------------------------------------------------------------------------------------------------
// GC modules (P20 Task 14)

namespace
{

/// The GC module of entropy @p index (GeneratorMode::GarbageCollection).
[[nodiscard]] std::vector<std::byte> gcModuleOf(uint32_t index)
{
    return generateModule(entropyOf(index), GeneratorLimits {}, GeneratorMode::GarbageCollection);
}

/// Whether @p module defines a struct or an array type.
[[nodiscard]] bool hasGcTypes(validate::ValidatedModule const& module)
{
    return std::ranges::any_of(module.module().types, [](binary::SubType const& type) {
        return !std::holds_alternative<binary::FuncType>(type.composite);
    });
}

} // namespace

TEST_CASE("ModuleGenerator.gcModulesValidate")
{
    // 10^4 GC modules validate under the generator's features, each with a recursion group of struct and
    // array types; and where ISOLINE_WASM_TOOLS names the pinned wasm-tools (scripts/tools.lock), it agrees:
    // the oracle validates each of them too.
    auto const count = execution::testing::numberFromEnvironment("ISOLINE_GC_MODULES", 10'000);
    auto const wasmTools = core::LiveEnvironment {}.get("ISOLINE_WASM_TOOLS");
    auto const scratch =
        differential::testing::ScratchDirectory { std::filesystem::current_path() / "gc-modules-validate" };
    auto runner = differential::ProcessRunner { scratch.path() };
    auto files = differential::ReusedModuleFile { scratch.path() };
    auto withGcTypes = uint64_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(count)))
    {
        auto const module = gcModuleOf(index);
        auto result = validate::ValidatedModule::load(module,
                                                      GeneratorFeatures,
                                                      binary::DecodeLimits {},
                                                      validate::BodyOrder::InSectionOrder,
                                                      differential::ComparedUnrunnableProposals);
        if (!result)
            UNSCOPED_INFO("entropy " << index << ": " << describe(result.error()));
        REQUIRE(result.has_value());
        auto const& validated = *result;
        withGcTypes += hasGcTypes(*validated) ? 1 : 0;
        if (!wasmTools || wasmTools->empty())
            continue;
        auto const file = files.write(module);
        REQUIRE(file.has_value());
        auto const arguments = std::vector<std::string> { "validate", "--features=all", file->string() };
        auto const ran =
            runner.run(std::filesystem::path { *wasmTools }, arguments, std::chrono::seconds { 30 });
        REQUIRE(ran.has_value());
        if (ran->exitCode != 0)
            UNSCOPED_INFO("entropy " << index << ": wasm-tools refuses it: " << ran->standardError);
        REQUIRE(ran->exitCode == 0);
    }
    if (!wasmTools)
        WARN("ISOLINE_WASM_TOOLS is not set: Isoline's validator alone checked the modules");
    // Every module past the empty entropy's has its GC types.
    CHECK(withGcTypes + 1 >= static_cast<uint64_t>(count));
}

TEST_CASE("ModuleGenerator.gcModulesCapTheirGlobals")
{
    // The stress collector walks every global at each of its collections (P20b's campaign timed out on
    // modules of 12,463 to 32,766 of them), so a GC module's tail of extra globals stays within
    // maxGcExtraGlobals; a module of another mode keeps maxExtraGlobals. The extra globals are the immutable
    // ones: the module's own are mutable.
    constexpr auto Seeds = uint32_t { 200 };
    constexpr auto Cap = uint32_t { 64 };
    auto const limits = GeneratorLimits { .maxGcExtraGlobals = Cap };
    auto const extraGlobalsOf = [](validate::ValidatedModule const& module) {
        return std::ranges::count_if(module.module().globals, [](binary::Global const& global) {
            return global.type.mutability == binary::Mutability::Const;
        });
    };
    auto gcTails = 0;
    auto widestHarness = std::ptrdiff_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, Seeds))
    {
        auto const entropy = randomBytes(std::size_t { 8 } << 10, 1'000 + index);
        auto const gc = loaded(generateModule(entropy, limits, GeneratorMode::GarbageCollection), index);
        auto const gcGlobals = extraGlobalsOf(*gc);
        INFO("entropy " << index);
        CHECK(gcGlobals <= std::ptrdiff_t { Cap });
        gcTails += gcGlobals > 0 ? 1 : 0;
        auto const harness = loaded(generateModule(entropy, limits, GeneratorMode::Harness), index);
        widestHarness = std::max(widestHarness, extraGlobalsOf(*harness));
    }
    INFO("GC tails " << gcTails << ", widest harness tail " << widestHarness);
    CHECK(gcTails > 0);                            // The GC modules reach the tail.
    CHECK(widestHarness > std::ptrdiff_t { Cap }); // The other modes keep theirs.
}

TEST_CASE("ModuleGenerator.forcesCollections")
{
    // A GC module's calls collect: at least one completed collection in at least 30 % of the seeds, under
    // the reference interpreter within differential::FuzzLimits.
    constexpr auto Seeds = uint32_t { 200 };
    auto const runner = differential::DifferentialRunner { { differential::referenceParticipant(),
                                                             differential::referenceParticipant() },
                                                           differential::Lane::Deterministic,
                                                           differential::FuzzLimits,
                                                           {} };
    auto collecting = uint32_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 3 }, Seeds + 3))
    {
        auto const module = gcModuleOf(index);
        auto const observations = runner.observe(module, differential::seedBytes(index));
        REQUIRE(observations.has_value());
        auto const& first = observations->front();
        REQUIRE(first.observation.has_value());
        // A collection of the GC heap: one completed by a call after which the heap holds objects, not an
        // exception sweep alone.
        auto const collectsObjects = std::ranges::any_of(first.observation->calls, [](auto const& call) {
            return call.collections > 0 && call.gcLiveBytes > 0;
        });
        collecting += collectsObjects ? 1 : 0;
    }
    INFO(collecting << " of " << Seeds << " seeds collected");
    CHECK(collecting * 10 >= Seeds * 3);
}

TEST_CASE("Differential.stressLaneEqualsPlain")
{
    // The stress lane (--stress-collector): the reference under the stress collector against the reference
    // without it agrees on GC modules, steps included (D5), gcLiveBytes and collections left out; and the
    // runs are not vacuous: they hold objects.
    constexpr auto Seeds = uint32_t { 100 };
    auto const participants = std::to_array({ differential::referenceParticipant() });
    auto const runner = differential::DifferentialRunner { differential::underStressCollector(participants),
                                                           differential::Lane::Deterministic,
                                                           differential::FuzzLimits,
                                                           {} };
    REQUIRE(runner.observe(gcModuleOf(3), differential::seedBytes(3)).has_value());
    auto objects = uint64_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 3 }, Seeds + 3))
    {
        auto const module = gcModuleOf(index);
        auto const observations = runner.observe(module, differential::seedBytes(index));
        REQUIRE(observations.has_value());
        for (auto const& call: observations->front().observation->calls)
            objects += call.references.size();
        auto const verdict = runner.compare(module, differential::seedBytes(index), *observations);
        if (!verdict)
            UNSCOPED_INFO("entropy " << index << ": " << verdict.error().participant << " differs in "
                                     << verdict.error().field << ": expected " << verdict.error().expected
                                     << ", actual " << verdict.error().actual);
        CHECK(verdict.has_value());
    }
    CHECK(objects > 0);
}

TEST_CASE("Differential.stressLaneInterruptsAtTheSamePoll")
{
    // The P20 Task 17 smoke's findings: the interrupted call of a stress-lane run is interrupted at the same
    // poll on either collector, as the plan counts the polls a collection takes (PollSite::Collection, which
    // the stress collector takes more of) apart. Each input is the smoke's: its seed, then 2 KiB of
    // entropy from a generator seeded by it.
    auto const options = fuzz::parseFuzzRowOptions(std::to_array<std::string_view>(
        { "-isoline_participants=reference", "-isoline_features=gc", "-isoline_collector=stress" }));
    REQUIRE(options.has_value());
    auto const selection = fuzz::selectionFor(*options, differential::EngineSet::Explicit);
    auto const seed = GENERATE(uint64_t { 1'164 }, uint64_t { 2'001 }, uint64_t { 2'405 });
    CAPTURE(seed);
    auto input = std::vector<std::byte>(fuzz::ArgumentSeedBytes);
    std::ranges::copy(differential::seedBytes(seed), input.begin());
    auto bits = std::mt19937_64 { seed };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 2'048))
        input.push_back(static_cast<std::byte>(bits() & 0xFFU));
    auto const verdict = fuzz::runDifferential(input, selection);
    if (!verdict)
        UNSCOPED_INFO(verdict.error().participant << " differs in " << verdict.error().field << ": expected "
                                                  << verdict.error().expected << ", actual "
                                                  << verdict.error().actual);
    CHECK(verdict == differential::Verdict::Agree);
}

TEST_CASE("Differential.stressLaneOfARow")
{
    // A fuzz-table row's flags select the stress lane: -isoline_collector=stress on feature set gc.
    auto const options = fuzz::parseFuzzRowOptions(std::to_array<std::string_view>(
        { "-isoline_participants=reference", "-isoline_features=gc", "-isoline_collector=stress" }));
    REQUIRE(options.has_value());
    CHECK(fuzz::checkParticipants(*options, fuzz::thisParticipantHost(differential::EngineSet::Explicit))
              .has_value());
    auto const selection = fuzz::selectionFor(*options, differential::EngineSet::Explicit);
    auto const participants = selection.participants(differential::Lane::Deterministic);
    REQUIRE(participants.size() == 2);
    CHECK(participants[0].collector == differential::ParticipantCollector::Copying);
    CHECK(participants[1].collector == differential::ParticipantCollector::Stress);
    CHECK(participants[1].name == "reference.stress");
    // A gc row names its participants: `every` is refused, on any host.
    auto const every = fuzz::parseFuzzRowOptions(
        std::to_array<std::string_view>({ "-isoline_participants=every", "-isoline_features=gc" }));
    REQUIRE(every.has_value());
    auto const refused =
        fuzz::checkParticipants(*every, fuzz::thisParticipantHost(differential::EngineSet::Explicit));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().kind == fuzz::FuzzRowOptionsErrorKind::GarbageCollectionDeferred);
}

TEST_CASE("Differential.compiledJoinsGcLanes")
{
    // P20b (D17): the compiled engine runs GC, so a gc row may name its explicit participant, and its runs
    // over GC modules agree with the reference in every active lane, on either collector: lane 1 exactly,
    // lane 2 by D6's verdict. The P20b campaign's gc-compiled-x86-64, gc-compiled-arm64 and
    // gc-compiled-stress rows (tests/fuzz/targets.txt) are this case under libFuzzer. On the stress lane,
    // lane 2 compares the compiled engine with the reference at its relaxed SIMD choices, which names
    // exceptions by content as the first one does (finding A of campaigns/p20b.json: it named them by
    // address, so that 14 of these inputs differed in the exception a call threw).
    // The typed entries' participant joins them too: its calls return through the typed lane, whose end
    // adopts what they allocated inline (finding B: it left them to a later call, so that the heap's bytes
    // differed from the reference's in lane 1 on 17 of these inputs).
    if (!differential::hasCompiledEngine())
        return;
    auto const participant =
        GENERATE(std::string_view { "compiled-explicit" }, std::string_view { "compiled-typed" });
    auto const collector = GENERATE(std::string_view { "copying" }, std::string_view { "stress" });
    CAPTURE(participant, collector);
    auto const participantsFlag = std::format("-isoline_participants=reference,{}", participant);
    auto const collectorFlag = std::format("-isoline_collector={}", collector);
    auto const options = fuzz::parseFuzzRowOptions(
        std::to_array<std::string_view>({ participantsFlag, "-isoline_features=gc", collectorFlag }));
    REQUIRE(options.has_value());
    REQUIRE(fuzz::checkParticipants(*options, fuzz::thisParticipantHost(differential::EngineSet::Explicit))
                .has_value());
    auto const selection = fuzz::selectionFor(*options, differential::EngineSet::Explicit);
    // The reference and the compiled engine; on the stress lane, the reference first, then each under the
    // stress collector.
    auto const stressed = options->collector == differential::ParticipantCollector::Stress;
    CHECK(selection.participants(differential::Lane::Deterministic).size() == (stressed ? 3U : 2U));

    constexpr auto Seeds = uint32_t { 40 };
    auto agreed = uint32_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 3 }, Seeds + 3))
    {
        auto input = std::vector<std::byte>(fuzz::ArgumentSeedBytes);
        std::ranges::copy(differential::seedBytes(index), input.begin());
        std::ranges::copy(entropyOf(index), std::back_inserter(input));
        auto const verdict = fuzz::runDifferential(input, selection);
        if (!verdict)
            UNSCOPED_INFO("entropy " << index << ": " << verdict.error().participant << " differs in "
                                     << verdict.error().field << ": expected " << verdict.error().expected
                                     << ", actual " << verdict.error().actual);
        CHECK(verdict.has_value());
        agreed += verdict == differential::Verdict::Agree ? 1 : 0;
    }
    // Not vacuous: a run the compiled engine refused would be Inconclusive.
    CHECK(agreed == Seeds);
}

TEST_CASE("Differential.debugCodeAgreesOnGeneratedModules")
{
    // Debug code on generated modules: its outcomes are the reference's, and so is its state before every
    // instruction (differential::debugCodeParticipants()), in every active lane; on GC modules on either
    // collector.
    struct Row
    {
        std::string_view features;
        std::string_view collector;
    };
    auto const row = GENERATE(Row { .features = "full", .collector = "copying" },
                              Row { .features = "gc", .collector = "copying" },
                              Row { .features = "gc", .collector = "stress" });
    CAPTURE(row.features, row.collector);
    auto const featuresFlag = std::format("-isoline_features={}", row.features);
    auto const collectorFlag = std::format("-isoline_collector={}", row.collector);
    auto const options = fuzz::parseFuzzRowOptions(std::to_array<std::string_view>(
        { "-isoline_participants=reference,debug-code", featuresFlag, collectorFlag }));
    REQUIRE(options.has_value());
    REQUIRE(fuzz::checkParticipants(*options, fuzz::thisParticipantHost(differential::EngineSet::Explicit))
                .has_value());
    auto const selection = fuzz::selectionFor(*options, differential::EngineSet::Explicit);

    constexpr auto Seeds = uint32_t { 24 };
    for (auto const index: std::views::iota(uint32_t { 3 }, Seeds + 3))
    {
        auto input = std::vector<std::byte>(fuzz::ArgumentSeedBytes);
        std::ranges::copy(differential::seedBytes(index), input.begin());
        std::ranges::copy(entropyOf(index), std::back_inserter(input));
        auto const verdict = fuzz::runDifferential(input, selection);
        if (!verdict)
            UNSCOPED_INFO("entropy " << index << ": " << verdict.error().participant << " differs in "
                                     << verdict.error().field << ": expected " << verdict.error().expected
                                     << ", actual " << verdict.error().actual);
        CHECK(verdict == differential::Verdict::Agree);
    }
}

TEST_CASE("Differential.interpreterJoinsGcLanes")
{
    // P20 Task 17: the fast interpreter runs GC, so a gc row may name it, on either collector; on the stress
    // lane every dispatch runs under the stress collector. The row's runs over GC modules agree with the
    // reference in every active lane.
    auto const collector = GENERATE(std::string_view { "copying" }, std::string_view { "stress" });
    CAPTURE(collector);
    auto const collectorFlag = std::format("-isoline_collector={}", collector);
    auto const options = fuzz::parseFuzzRowOptions(std::to_array<std::string_view>(
        { "-isoline_participants=reference,interpreter", "-isoline_features=gc", collectorFlag }));
    REQUIRE(options.has_value());
    REQUIRE(fuzz::checkParticipants(*options, fuzz::thisParticipantHost(differential::EngineSet::Explicit))
                .has_value());
    auto const selection = fuzz::selectionFor(*options, differential::EngineSet::Explicit);
    auto const participants = selection.participants(differential::Lane::Deterministic);
    auto const dispatches = interpreter::availableDispatches().size();
    auto const stressed = options->collector == differential::ParticipantCollector::Stress;
    // The reference and each dispatch; on the stress lane, the reference first, then each under the stress
    // collector.
    CHECK(participants.size() == (stressed ? 2 : 1) + dispatches);
    auto const stressedInterpreters = std::ranges::count_if(participants, [](auto const& participant) {
        return participant.collector == differential::ParticipantCollector::Stress
               && std::string_view { participant.name }.starts_with("interpreter.");
    });
    CHECK(static_cast<std::size_t>(stressedInterpreters) == (stressed ? dispatches : 0));

    constexpr auto Seeds = uint32_t { 40 };
    auto agreed = uint32_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 3 }, Seeds + 3))
    {
        auto input = std::vector<std::byte>(fuzz::ArgumentSeedBytes);
        std::ranges::copy(differential::seedBytes(index), input.begin());
        std::ranges::copy(entropyOf(index), std::back_inserter(input));
        auto const verdict = fuzz::runDifferential(input, selection);
        if (!verdict)
            UNSCOPED_INFO("entropy " << index << ": " << verdict.error().participant << " differs in "
                                     << verdict.error().field << ": expected " << verdict.error().expected
                                     << ", actual " << verdict.error().actual);
        CHECK(verdict.has_value());
        agreed += verdict == differential::Verdict::Agree ? 1 : 0;
    }
    // Not vacuous: a run the interpreter refused would be Inconclusive.
    CHECK(agreed == Seeds);
}

namespace
{

/// The pair of entropy @p index, in the compiled mode.
[[nodiscard]] fuzz::LinkedPair pairOf(uint32_t index)
{
    return fuzz::generateLinkedPair(entropyOf(index), GeneratorLimits {}, GeneratorMode::Compiled);
}

/// The imports of @p module that name the provider.
[[nodiscard]] std::vector<binary::Import> providerImports(binary::Module const& module)
{
    auto found = std::vector<binary::Import> {};
    std::ranges::copy_if(module.imports, std::back_inserter(found), [&](binary::Import const& entry) {
        return binary::importModuleOf(module, entry) == fuzz::ProviderModuleName;
    });
    return found;
}

/// Which of the six call instructions of @p consumer cross into the provider: a call or a reference of an
/// imported function, or a call through the provider's table, table 0.
[[nodiscard]] std::set<binary::Opcode> crossingCalls(binary::Module const& consumer)
{
    using enum binary::Opcode;
    auto const imported = consumer.importedCount(binary::ExternKind::Func);
    auto const isProviders = [&](uint32_t function) {
        return function >= fuzz::HostImports.size() && function < imported;
    };
    auto found = std::set<binary::Opcode> {};
    for (auto const& function: consumer.code)
    {
        auto previous = binary::Instruction {};
        for (auto const& instruction: function.body)
        {
            switch (instruction.opcode)
            {
                case Call:
                case ReturnCall:
                    if (isProviders(instruction.a))
                        found.insert(instruction.opcode);
                    break;
                case CallRef:
                case ReturnCallRef:
                    if (previous.opcode == RefFunc && isProviders(previous.a))
                        found.insert(instruction.opcode);
                    break;
                case CallIndirect:
                case ReturnCallIndirect:
                    if (instruction.b == 0)
                        found.insert(instruction.opcode);
                    break;
                default: break;
            }
            previous = instruction;
        }
    }
    return found;
}

} // namespace

TEST_CASE("ModuleGenerator.linkedPairsLink")
{
    // Both modules validate, and every import the consumer takes from the provider names an export of the
    // same kind and type: the pair links whatever the entropy.
    auto importedFunctions = uint64_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, SeedCount))
    {
        auto const pair = pairOf(index);
        auto const provider = loaded(pair.provider, index);
        auto const consumer = loaded(pair.consumer, index);
        auto const& from = provider->module();
        auto const& into = consumer->module();
        auto tables = 0;
        for (auto const& entry: providerImports(into))
        {
            auto const exported = std::ranges::find(from.exports, entry.name, &binary::Export::name);
            INFO("entropy " << index << ", import " << entry.name);
            REQUIRE(exported != from.exports.end());
            REQUIRE(exported->kind == entry.kind);
            if (entry.kind == binary::ExternKind::Table)
            {
                ++tables;
                REQUIRE(exported->index < from.tables.size());
                CHECK(from.tables[exported->index].type.element == entry.table.element);
                CHECK(from.tables[exported->index].type.limits == entry.table.limits);
                continue;
            }
            REQUIRE(entry.kind == binary::ExternKind::Func);
            ++importedFunctions;
            auto const defined = exported->index - from.importedCount(binary::ExternKind::Func);
            REQUIRE(defined < from.functions.size());
            auto const& wanted = into.funcType(entry.typeIndex);
            auto const& given = from.funcType(from.functions[defined]);
            CHECK(wanted == given);
        }
        CHECK(tables == 1);
    }
    CHECK(importedFunctions >= SeedCount);
}

TEST_CASE("ModuleGenerator.linkedPairsCrossByEveryCall")
{
    using enum binary::Opcode;
    auto missing = std::set { Call, CallIndirect, CallRef, ReturnCall, ReturnCallIndirect, ReturnCallRef };
    // And back: the consumer's functions in the provider's table, which the provider's call_indirect reads.
    auto writesBack = false;
    for (auto const index: std::views::iota(uint32_t { 0 }, SeedCount))
    {
        if (missing.empty() && writesBack)
            break;
        auto const consumer = loaded(pairOf(index).consumer, index);
        for (auto const opcode: crossingCalls(consumer->module()))
            missing.erase(opcode);
        writesBack =
            writesBack
            || std::ranges::any_of(consumer->module().elements, [](binary::ElementSegment const& segment) {
                   return segment.mode == binary::SegmentMode::Active && segment.table == 0;
               });
    }
    for (auto const opcode: missing)
        UNSCOPED_INFO("never crosses: " << binary::opcodeInfo(opcode).text);
    CHECK(missing.empty());
    CHECK(writesBack);
}

TEST_CASE("ModuleGenerator.linkedPairsAreDeterministicAndBounded")
{
    constexpr auto Seeds = uint32_t { 200 };
    auto distinct = std::set<uint64_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, Seeds))
    {
        auto const first = pairOf(index);
        auto const second = pairOf(index);
        CHECK(first.provider == second.provider);
        CHECK(first.consumer == second.consumer);
        distinct.insert(differential::memoryDigest(first.consumer));
        CHECK(first.provider != first.consumer);
    }
    CHECK(distinct.size() >= Seeds * 9 / 10);

    constexpr auto EntropyBytes = std::size_t { 64 } << 10;
    for (auto const& limits: std::to_array<GeneratorLimits>({
             GeneratorLimits {},
             { .maxFunctions = 0 },
             { .maxFunctions = 1, .maxBodyInstructions = 0, .maxNesting = 0 },
             { .maxFunctions = 64, .maxBodyInstructions = 0, .maxExtraGlobals = 0, .maxExtraFunctions = 0 },
         }))
        for (auto const& entropy: { std::vector<std::byte> {},
                                    filled(1, 0xFF),
                                    filled(EntropyBytes, 0xFF),
                                    filled(EntropyBytes, 0x00),
                                    randomBytes(EntropyBytes, 1) })
        {
            auto const pair = fuzz::generateLinkedPair(entropy, limits, GeneratorMode::Compiled);
            CHECK(pair.provider.size() <= fuzz::maxLinkedModuleBytes(limits));
            CHECK(pair.consumer.size() <= fuzz::maxLinkedModuleBytes(limits));
            [[maybe_unused]] auto const provider = loaded(pair.provider, limits.maxFunctions);
            [[maybe_unused]] auto const consumer = loaded(pair.consumer, limits.maxFunctions);
        }
}

namespace
{

/// How many generated pairs the engines run.
constexpr auto RunPairs = uint32_t { 200 };

/// A generated pair, loaded, with what a run of it on the engines takes.
struct RunnablePair
{
    fuzz::LinkedPair pair;                           ///< Both modules' bytes.
    std::vector<differential::LoadedModule> loaded;  ///< Both, in the order they are instantiated.
    std::array<std::byte, sizeof(uint64_t)> seed {}; ///< What the calls' arguments are derived from.

    /// The modules, in the order they are instantiated: views of pair, which must outlive them.
    [[nodiscard]] std::array<differential::LinkedModule, 2> modules() const
    {
        return { differential::LinkedModule { .name = fuzz::ProviderModuleName, .bytes = pair.provider },
                 differential::LinkedModule { .name = "consumer", .bytes = pair.consumer } };
    }

    /// A runner of @p participants in @p lane, within the work budget of the differential target, whose steps
    /// are capped: past the cap a call only repeats its loop, and a debug build takes minutes over them.
    [[nodiscard]] differential::DifferentialRunner runner(std::vector<differential::Participant> participants,
                                                          differential::Lane lane) const
    {
        constexpr auto MaxSteps = uint64_t { 2'000 };
        auto limits = differential::laneLimitsFor(loaded, participants, differential::thisBuild().slowdown);
        limits.maxSteps = std::min(limits.maxSteps, MaxSteps);
        return differential::DifferentialRunner {
            std::move(participants), lane, limits, differential::interruptionFor(seed)
        };
    }
};

/// The pair of entropy @p index with floats canonicalized as they are made, for the engines to run.
[[nodiscard]] RunnablePair runnablePairOf(uint32_t index)
{
    auto const limits = GeneratorLimits { .maxBodyInstructions = 100,
                                          .maxExtraGlobals = 64,
                                          .maxExtraFunctions = 64,
                                          .nans = fuzz::NanPolicy::Canonicalize };
    auto runnable =
        RunnablePair { .pair = fuzz::generateLinkedPair(entropyOf(index), limits, GeneratorMode::Compiled),
                       .loaded = {},
                       .seed = differential::seedBytes(index) };
    auto loadedModules = differential::loadForComparison(runnable.modules());
    INFO("entropy " << index);
    REQUIRE(loadedModules.has_value());
    runnable.loaded = std::move(*loadedModules);
    return runnable;
}

} // namespace

TEST_CASE("Differential.linkedPairsAgree")
{
    // Generated pairs on every engine in both lanes, within the work budget of the differential target: every
    // engine agrees, on floats canonicalized as they are made. That the runs cross is
    // linkedPairsCrossAsTheyRun's, over the same pairs.
    auto const seeds = seedsOfThisEntry(RunPairs);
    auto linked = std::size_t { 0 };
    for (auto const index: seeds)
    {
        auto const pair = runnablePairOf(index);
        for (auto const lane: differential::EveryLane)
        {
            auto const runner = pair.runner(differential::everyEngine(lane), lane);
            auto const observations = runner.observe(pair.loaded, pair.seed);
            if (observations.front().observation && observations.front().observation->instantiation.empty())
                ++linked;
            auto const outcome =
                runner.compare(pair.modules(), pair.seed, observations, differential::ModuleNans::Canonical);
            INFO("entropy " << index << " in lane " << differential::nameOf(lane));
            if (!outcome)
                UNSCOPED_INFO(outcome.error().participant << " in " << outcome.error().field
                                                          << "\n  expected " << outcome.error().expected
                                                          << "\n  actual   " << outcome.error().actual);
            REQUIRE(outcome.has_value());
            CHECK(*outcome == differential::Verdict::Agree);
        }
    }
    // Most pairs instantiate both modules, in both lanes.
    CHECK(linked > seeds.size());
}

TEST_CASE("Differential.linkedPairsCrossAsTheyRun")
{
    // The pairs linkedPairsAgree compares cross by each of the six call forms, and back into the waiting
    // consumer: counted as they happen, on the reference alone, not inferred from the code. A call back
    // within an invocation the host nested is not asked for here: 4'000 generated pairs made none. The
    // hand-written pair of Differential.linkedModulesAgree makes one and holds the runner to it.
    using enum binary::Opcode;
    auto const crossings = std::make_shared<differential::Crossings>();
    for (auto const index: std::views::iota(uint32_t { 0 }, RunPairs))
    {
        auto const pair = runnablePairOf(index);
        for (auto const lane: differential::EveryLane)
        {
            auto const observations =
                pair.runner({ differential::crossingsParticipant(pair.loaded, crossings) }, lane)
                    .observe(pair.loaded, pair.seed);
            CHECK(observations.front().observation.has_value());
        }
    }
    for (auto const opcode: { Call, CallIndirect, CallRef, ReturnCall, ReturnCallIndirect, ReturnCallRef })
    {
        INFO(binary::opcodeInfo(opcode).text);
        CHECK(crossings->calls[opcode] > 0);
    }
    CHECK(crossings->back > 0);
}
