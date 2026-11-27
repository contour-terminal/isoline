// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ModuleGenerator.hpp"
#include <Comparison.hpp>
#include <Corpus.hpp>
#include <DifferentialRunner.hpp>
#include <Observation.hpp>
#include <isoline/Features.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/ValidationError.hpp>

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
    auto result = validate::ValidatedModule::load(module, GeneratorFeatures, binary::DecodeLimits {});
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
        if (GeneratorFeatures.includes(row.required))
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

/// Every PollSite a module's code can poll at: every enumerator but the embedder's own.
[[nodiscard]] std::set<runtime::PollSite> everyPollSite()
{
    auto sites = std::set<runtime::PollSite> {};
    for (auto const site:
         std::views::iota(uint8_t { 0 }, uint8_t { std::to_underlying(runtime::LastPollSite) + 1 }))
        sites.insert(static_cast<runtime::PollSite>(site));
    // The embedder's own poll (Store::poll()), which no module's code reaches.
    sites.erase(runtime::PollSite::HostBulk);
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
            auto const& type = decoded.types[function.typeIndex];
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
