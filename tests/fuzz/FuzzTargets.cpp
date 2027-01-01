// SPDX-License-Identifier: Apache-2.0
#include "FuzzTargets.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <Corpus.hpp>
#include <DifferentialRunner.hpp>
#include <Observation.hpp>
#include <WorkBudget.hpp>
#include <isoline/Features.hpp>
#include <isoline/HostTarget.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/compiler/CodeDump.hpp>
#include <isoline/compiler/CodeMap.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::fuzz
{

namespace
{

    /// A generated module the harness does not compare: the generator's fault, which the target reports as
    /// a divergence of its own.
    [[nodiscard]] differential::Divergence generatorDivergence(differential::Applicability applicability)
    {
        return differential::Divergence { .participant = "generator",
                                          .field = "validation",
                                          .expected = "a module every engine compares",
                                          .actual = std::string { differential::describe(applicability) } };
    }

    /// The generator limits of @p row's lane for @p selection.
    [[nodiscard]] GeneratorLimits generatorLimitsFor(DifferentialLaneRow const& row,
                                                     DifferentialSelection const& selection)
    {
        auto limits = DifferentialGeneratorLimits;
        limits.maxExtraGlobals =
            CollectorGenerations[std::to_underlying(selection.collector)].maxExtraGlobals;
        limits.nans = row.nans;
        limits.compiledFeatures = selection.compiledFeatures;
        limits.accessEdges = EngineSetGenerations[std::to_underlying(selection.engines)].accessEdges;
        return limits;
    }

    /// The name of a linked pair's consumer in the observations; the provider's is ProviderModuleName.
    constexpr auto ConsumerModuleName = std::string_view { "consumer" };

    /// The modules an input generates, in the order they are instantiated, each with its LinkedModule::name.
    struct GeneratedModule
    {
        std::string_view name;
        std::vector<std::byte> bytes;
    };

    /// The modules of @p input in @p row's lane for @p selection: of its form.
    [[nodiscard]] std::vector<GeneratedModule> generatedModules(DifferentialInput const& input,
                                                                DifferentialLaneRow const& row,
                                                                DifferentialSelection const& selection)
    {
        auto modules = std::vector<GeneratedModule> {};
        switch (selection.form)
        {
            case DifferentialForm::LoneModule:
                modules.push_back({ .name = {},
                                    .bytes = differentialModule(input,
                                                                row,
                                                                selection.engines,
                                                                selection.modes,
                                                                selection.compiledFeatures,
                                                                selection.collector) });
                break;
            case DifferentialForm::LinkedPair: {
                auto pair = differentialPair(input, row, selection);
                modules.push_back({ .name = ProviderModuleName, .bytes = std::move(pair.provider) });
                modules.push_back({ .name = ConsumerModuleName, .bytes = std::move(pair.consumer) });
                break;
            }
        }
        return modules;
    }

    /// Observes the modules of @p input in @p row's lane on @p selection's participants and compares. The
    /// lanes' modules differ in their NaN policy, so each lane observes its reference itself. A compiled-mode
    /// module the compiled participant refuses a deferred feature of is the generator's divergence: its mode
    /// promises the compiled features.
    [[nodiscard]] std::expected<differential::Verdict, differential::Divergence> compareInLane(
        DifferentialLaneRow const& row,
        DifferentialSelection const& selection,
        DifferentialInput const& input,
        std::span<std::byte const> seed)
    {
        auto const generated = generatedModules(input, row, selection);
        auto modules = std::vector<differential::LinkedModule> {};
        for (auto const& module: generated)
            modules.push_back({ .name = module.name, .bytes = module.bytes });
        // Loaded once: the limits are sized from the same modules the participants observe.
        auto const loaded = differential::loadForComparison(modules);
        if (!loaded)
            return std::unexpected { generatorDivergence(loaded.error()) };
        auto const runner = differentialRunnerFor(*loaded, row, selection, seed);
        auto const observations = runner.observe(*loaded, seed);
        auto const nans = row.nans == NanPolicy::Canonicalize ? differential::ModuleNans::Canonical
                                                              : differential::ModuleNans::Arbitrary;
        auto const verdict = runner.compare(modules, seed, observations, nans);
        if (verdict && isFindingFor(generatorModeFor(row, selection.modes, input.seed), *verdict))
            return std::unexpected { differential::Divergence {
                .participant = "generator",
                .field = "compiled features",
                .expected = "a module the compiled engine compiles",
                .actual = "one it refuses for a deferred feature" } };
        return verdict;
    }

} // namespace

differential::DifferentialRunner differentialRunnerFor(std::span<differential::LoadedModule const> modules,
                                                       DifferentialLaneRow const& row,
                                                       DifferentialSelection const& selection,
                                                       std::span<std::byte const> seed)
{
    auto participants =
        selection.participants
            ? selection.participants(row.lane)
            : differential::EngineSets[std::to_underlying(selection.engines)].participants(row.lane);
    auto const limits =
        differential::laneLimitsFor(modules, participants, differential::thisBuild().slowdown);
    return differential::DifferentialRunner {
        std::move(participants), row.lane, limits, differential::interruptionFor(seed), DifferentialObservers
    };
}

DifferentialInput splitDifferentialInput(std::span<std::byte const> input) noexcept
{
    auto const head = input.first(std::min(input.size(), ArgumentSeedBytes));
    auto seed = uint64_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, head.size()))
        seed |= std::to_integer<uint64_t>(head[index]) << (8 * index);
    return DifferentialInput { .seed = seed, .moduleEntropy = input.subspan(head.size()) };
}

bool isFindingFor(GeneratorMode mode, differential::Verdict verdict) noexcept
{
    return verdict == differential::Verdict::Finding
           || (verdict == differential::Verdict::Inconclusive && mode == GeneratorMode::Compiled);
}

GeneratorMode generatorModeFor(DifferentialLaneRow const& row, uint64_t seed) noexcept
{
    return generatorModeFor(row, {}, seed);
}

GeneratorMode generatorModeFor(DifferentialLaneRow const& row,
                               std::span<GeneratorMode const> modes,
                               uint64_t seed) noexcept
{
    constexpr auto HalfBits = 32U;
    auto const chosen = modes.empty() ? row.modes : modes;
    return chosen[(seed >> HalfBits) % chosen.size()];
}

std::vector<std::byte> differentialModule(DifferentialInput const& input, DifferentialLaneRow const& row)
{
    return differentialModule(input, row, EngineSet::Explicit);
}

std::vector<std::byte> differentialModule(DifferentialInput const& input,
                                          DifferentialLaneRow const& row,
                                          EngineSet engines)
{
    return differentialModule(input, row, engines, {});
}

std::vector<std::byte> differentialModule(DifferentialInput const& input,
                                          DifferentialLaneRow const& row,
                                          EngineSet engines,
                                          std::span<GeneratorMode const> modes)
{
    return differentialModule(input, row, engines, modes, CompiledGeneratorFeatures);
}

std::vector<std::byte> differentialModule(DifferentialInput const& input,
                                          DifferentialLaneRow const& row,
                                          EngineSet engines,
                                          std::span<GeneratorMode const> modes,
                                          FeatureSet compiledFeatures)
{
    return differentialModule(
        input, row, engines, modes, compiledFeatures, differential::ParticipantCollector::Copying);
}

std::vector<std::byte> differentialModule(DifferentialInput const& input,
                                          DifferentialLaneRow const& row,
                                          EngineSet engines,
                                          std::span<GeneratorMode const> modes,
                                          FeatureSet compiledFeatures,
                                          differential::ParticipantCollector collector)
{
    auto const limits = generatorLimitsFor(row,
                                           DifferentialSelection { .engines = engines,
                                                                   .modes = {},
                                                                   .participants = {},
                                                                   .compiledFeatures = compiledFeatures,
                                                                   .collector = collector });
    return generateModule(input.moduleEntropy, limits, generatorModeFor(row, modes, input.seed));
}

LinkedPair differentialPair(DifferentialInput const& input,
                            DifferentialLaneRow const& row,
                            DifferentialSelection const& selection)
{
    auto limits = generatorLimitsFor(row, selection);
    limits.maxExtraFunctions /= 2;
    limits.maxExtraGlobals /= 2;
    return generateLinkedPair(
        input.moduleEntropy, limits, generatorModeFor(row, selection.modes, input.seed));
}

std::expected<differential::Verdict, differential::Divergence> runDifferential(
    std::span<std::byte const> input, LaneSelection lanes)
{
    return runDifferential(input, lanes, EngineSet::Explicit);
}

std::expected<differential::Verdict, differential::Divergence> runDifferential(
    std::span<std::byte const> input, LaneSelection lanes, EngineSet engines)
{
    return runDifferential(
        input, DifferentialSelection { .lanes = lanes, .engines = engines, .modes = {}, .participants = {} });
}

std::expected<differential::Verdict, differential::Divergence> runDifferential(
    std::span<std::byte const> input, DifferentialSelection const& selection)
{
    auto const split = splitDifferentialInput(input);
    auto const seed = differential::seedBytes(split.seed);
    auto const isSelected = [&](DifferentialLaneRow const& row) {
        switch (selection.lanes)
        {
            case LaneSelection::Active: return row.activity == LaneActivity::Active;
            case LaneSelection::Deterministic: return row.lane == differential::Lane::Deterministic;
            case LaneSelection::Production: return row.lane == differential::Lane::Production;
        }
        return false;
    };
    auto verdict = differential::Verdict::Agree;
    for (auto const& row: DifferentialLanes)
    {
        if (!isSelected(row))
            continue;
        auto const compared = compareInLane(row, selection, split, seed);
        if (!compared)
            return std::unexpected { compared.error() };
        verdict = std::max(verdict, *compared);
    }
    return verdict;
}

std::expected<LoadVerdict, std::string> judgeLowering(LoweringMeasures const& measures)
{
    if (measures.peak > measures.budget)
        return std::unexpected { std::format(
            "the arena's peak {} passed its budget {}", measures.peak, measures.budget) };
    if (measures.refusal)
    {
        if (*measures.refusal == interpreter::LoweringFailure::Budget)
            return LoadVerdict::OverBudget;
        return std::unexpected { std::format(
            "lowering refused the module for another reason than the budget ({})",
            std::to_underlying(*measures.refusal)) };
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, measures.functions.size()))
    {
        auto const& function = measures.functions[index];
        if (function.words > function.bound)
            return std::unexpected { std::format("function {} lowered to {} code words, past its bound of {}",
                                                 index,
                                                 function.words,
                                                 function.bound) };
    }
    if (measures.work > interpreter::WorkPerBodyUnit * measures.bodyUnits)
        return std::unexpected { std::format("lowering did {} work for {} body units, past {} per unit",
                                             measures.work,
                                             measures.bodyUnits,
                                             interpreter::WorkPerBodyUnit) };
    return LoadVerdict::Lowered;
}

std::expected<LoadVerdict, std::string> runLoad(std::span<std::byte const> bytes, uint64_t compileBudget)
{
    auto const loaded = validate::ValidatedModule::load(bytes, FeatureSet::all(), binary::DecodeLimits {});
    if (!loaded)
        return LoadVerdict::Refused;
    auto const& module = (*loaded)->module();
    auto const arena =
        std::make_shared<runtime::CountingArena>(compileBudget, *std::pmr::new_delete_resource());
    auto const lowered =
        interpreter::lower(**loaded,
                           interpreter::LoweringConfig { .mode = runtime::ExecutionMode::Deterministic,
                                                         .dispatch = interpreter::Dispatch::Switch },
                           arena);
    auto measures = LoweringMeasures { .peak = arena->peak(),
                                       .budget = arena->budget(),
                                       .refusal = std::nullopt,
                                       .functions = {},
                                       .work = 0,
                                       .bodyUnits = 0 };
    if (!lowered)
    {
        measures.refusal = lowered.error().reason;
        return judgeLowering(measures);
    }
    auto const functions = (*lowered)->functions();
    for (auto const index: std::views::iota(std::size_t { 0 }, functions.size()))
        measures.functions.push_back(
            FunctionWords { .words = functions[index].code.size(),
                            .bound = interpreter::codeBoundWords(module.code[index]) });
    measures.work = (*lowered)->stats().work;
    measures.bodyUnits = (*lowered)->stats().bodyUnits;
    return judgeLowering(measures);
}

std::expected<LoadVerdict, std::string> runText(std::span<std::byte const> bytes)
{
    auto source = std::string(bytes.size(), '\0');
    std::ranges::transform(bytes, source.begin(), [](std::byte byte) { return static_cast<char>(byte); });
    auto limits = text::TextLimits {};
    limits.maxModuleBytes = TextModuleBytes;
    auto const compiled = text::compileText(source, limits);
    if (!compiled)
        return LoadVerdict::Refused;
    return runLoad(*compiled, LoadCompileBudget);
}

bool isCompileFinding(CompileSource source,
                      compiler::CompileError const& error,
                      uint64_t artifactBound,
                      compiler::machine::Architecture target) noexcept
{
    if (source == CompileSource::Generated)
        return true;
    if (error.code == compiler::CompileErrorCode::UnsupportedFeature)
        return differential::refusalOf(error, target) != differential::LoweringRefusal::DeferredFeature;
    if (error.code == compiler::CompileErrorCode::ArtifactTooLarge)
        return error.limit != artifactBound || error.requested <= artifactBound;
    return std::ranges::find(RawCompileFindings, error.code) != RawCompileFindings.end();
}

uint64_t artifactBoundOf(validate::ValidatedModule const& module,
                         compiler::CompileConfig const& config,
                         compiler::CompileError const& error) noexcept
{
    if (!error.function || *error.function >= module.module().code.size())
        return compiler::MaxModuleCodeBytes;
    return compiler::artifactCapOf(config.limits,
                                   config.target.architecture,
                                   compiler::artifactShapeOf(module.module(), *error.function));
}

CompileInput splitCompileInput(std::span<std::byte const> input) noexcept
{
    if (input.empty())
        return CompileInput {};
    auto const flags = std::to_integer<uint8_t>(input.front());
    auto const isSet = [flags](unsigned bit) {
        return ((flags >> bit) & 1U) != 0;
    };
    auto const architecture = CompileArchitectures[isSet(4) ? 1 : 0];
    // Every feature of the architecture compiled for: another architecture's would be refused.
    auto const features =
        isSet(2) ? compiler::machine::featuresOf(architecture) : compiler::machine::CpuFeatures {};
    return CompileInput {
        .source = isSet(0) ? CompileSource::Raw : CompileSource::Generated,
        .mode = isSet(1) ? runtime::ExecutionMode::Deterministic : runtime::ExecutionMode::Production,
        .features = features,
        .nans = isSet(3) ? NanPolicy::Canonicalize : NanPolicy::Raw,
        .architecture = architecture,
        .moduleBytes = input.subspan(1),
    };
}

std::expected<CompileVerdict, std::string> runCompile(std::span<std::byte const> input)
{
    return runCompile(input, CompiledGeneratorFeatures);
}

std::expected<CompileVerdict, std::string> runCompile(std::span<std::byte const> input,
                                                      FeatureSet compiledFeatures)
{
    auto const request = splitCompileInput(input);
    auto generated = std::vector<std::byte> {};
    auto bytes = request.moduleBytes;
    if (request.source == CompileSource::Generated)
    {
        auto limits = DifferentialGeneratorLimits;
        limits.nans = request.nans;
        limits.compiledFeatures = compiledFeatures;
        generated = generateModule(request.moduleBytes, limits, GeneratorMode::Compiled);
        bytes = generated;
    }
    // GC bodies load: the compiler compiles them (P20b), and GeneratorMode::Compiled draws them.
    auto const loaded = validate::ValidatedModule::load(bytes,
                                                        FeatureSet::all(),
                                                        binary::DecodeLimits {},
                                                        validate::BodyOrder::InSectionOrder,
                                                        differential::ComparedUnrunnableProposals);
    if (!loaded)
    {
        if (request.source == CompileSource::Generated)
            return std::unexpected { std::string { "a generated module does not validate" } };
        return CompileVerdict::Invalid;
    }
    auto const target = compiler::machine::createTarget(compiler::machine::TargetDescription {
        .architecture = request.architecture, .abi = HostOperatingSystemAbi, .features = request.features });
    if (!target)
        return std::unexpected { std::string { "the target refused its description" } };
    auto arena = runtime::CountingArena { CompileFuzzBudget, *std::pmr::new_delete_resource() };
    auto const cancellation = compiler::CompileCancellation {};
    auto const config = compiler::CompileConfig { (*target)->description(), request.mode };
    auto const compiler = compiler::Compiler { config, **target, arena, cancellation };
    auto const compiled = compiler.compile(**loaded);
    if (compiled)
        return CompileVerdict::Compiled;
    if (isCompileFinding(request.source,
                         compiled.error(),
                         artifactBoundOf(**loaded, config, compiled.error()),
                         config.target.architecture))
        return std::unexpected { std::format("the compiler refused a {} module: {}",
                                             request.source == CompileSource::Generated ? "generated" : "raw",
                                             compiler::describe(compiled.error())) };
    return CompileVerdict::Refused;
}

std::expected<void, std::string> runDisassembly(std::span<std::byte const> bytes)
{
    auto raw = std::vector<uint8_t> {};
    raw.reserve(bytes.size());
    for (auto const byte: bytes)
        raw.push_back(std::to_integer<uint8_t>(byte));
    for (auto const offset: std::views::iota(std::size_t { 0 }, raw.size()))
    {
        auto const rest = std::span { raw }.subspan(offset);
        auto const decoded = compiler::x86_64::decodeInstruction(rest);
        if (!decoded)
            continue;
        if (decoded->length == 0 || decoded->length > rest.size()
            || decoded->length > LongestInstructionBytes)
            return std::unexpected { std::format(
                "the instruction at {} is {} bytes long, of {} left", offset, decoded->length, rest.size()) };
        if (compiler::x86_64::textOf(*decoded).empty())
            return std::unexpected { std::format("the instruction at {} has no text", offset) };
    }
    if (bytes.size() > std::numeric_limits<uint32_t>::max())
        return {};
    auto const code = compiler::CompiledCode {
        .config = compiler::CompileConfig { compiler::machine::TargetDescription {
                                                .architecture = compiler::machine::Architecture::X64,
                                                .abi = compiler::machine::OperatingSystemAbi::SystemV,
                                                .features = {} },
                                            runtime::ExecutionMode::Production },
        .code = { bytes.begin(), bytes.end() },
        .codeBytes = static_cast<uint32_t>(bytes.size()),
        .functionOffsets = { 0 },
        .adapterOffsets = {},
        .trampolineOffset = 0,
        .trapExitOffset = 0,
        .frameCosts = {},
        .tailCodeOffsets = {},
        .typedEntryOffsets = {},
        .hostAdapterOffsets = {},
        .hostScratchValues = {},
        .adapterAreaBytes = {},
        .dataRanges = {},
        .faultSites = {},
        .frames = {},
        .unwindRecords = {},
        .callTargets = {},
        .unwindTableOffset = 0,
        .unwindTableBytes = 0
    };
    auto const map = std::vector { compiler::CodeRegion { .kind = compiler::CodeRegionKind::Function,
                                                          .functionIndex = 0,
                                                          .name = "f",
                                                          .offset = 0,
                                                          .size = static_cast<uint32_t>(bytes.size()) } };
    auto const dumped = compiler::dumpText(
        compiler::DumpFormat::Assembly, compiler::DumpInput { .code = code, .map = map, .selection = map });
    if (!dumped)
        return std::unexpected { std::format("the dump failed: {}", compiler::describe(dumped.error())) };
    return {};
}

} // namespace isoline::fuzz
