// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/HostTarget.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineChoice.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/FaultHandlers.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/RunnableHere.hpp>
#include <isoline/cache/IdentityEncoding.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/RootPolicy.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/garbagecollection/CollectorTraits.hpp>
#include <isoline/interpreter/DispatchKind.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

using isoline::api::BoundsChoice;
using isoline::api::CpuFeatureChoice;
using isoline::api::Engine;
using isoline::api::EngineChoiceEnvironment;
using isoline::api::EngineChoiceRequest;
using isoline::api::EngineConfig;
using isoline::api::EngineIdentity;
using isoline::api::ExecutionEngine;
using isoline::api::ExecutionMode;
using isoline::api::IdentityInputs;
using isoline::api::identityOf;
using isoline::api::InterpretedTarget;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::TargetDescription;
using isoline::interpreter::Dispatch;
using isoline::runtime::LayoutRow;

namespace
{

/// A CPU that has every feature of this host's architecture (the x86-64 ones where no architecture is the
/// host's): the native CPU of the table's rows.
class FullCpu final: public isoline::execution::ICpuFeatureProbe
{
  public:
    [[nodiscard]] CpuFeatures features() const noexcept override
    {
        return isoline::compiler::machine::featuresOf(
            isoline::HostArchitecture.value_or(isoline::compiler::machine::Architecture::X64));
    }
};

/// A system of 16 KiB pages, as Apple silicon's: a page size no layout row is a multiple of by accident.
class SixteenKiBPages final: public isoline::execution::IPageSizeProbe
{
  public:
    [[nodiscard]] uint64_t pageSize() const noexcept override { return uint64_t { 16 } << 10; }
};

/// A fault-handler provider that answers with no handler: the configurations of guard rows are read, never
/// constructed into an engine.
class NoHandlerProvider final: public isoline::api::IFaultHandlerProvider
{
  public:
    [[nodiscard]] isoline::api::FaultHandlerResult handler() override { return nullptr; }
};

/// How an engine bounds-checks.
enum class Bounds : uint8_t
{
    Explicit, ///< Every access checked.
    Guard,    ///< Guard pages, laid out by the row's LayoutRow.
};

/// Which CPU features the embedder names.
enum class Cpu : uint8_t
{
    Baseline, ///< None: the architecture's baseline.
    Native,   ///< The probe's.
};

/// The target an identity names, as a row expects it.
enum class Target : uint8_t
{
    Interpreted, ///< The interpreters' canonical target: x86-64, SystemV, no CPU features.
    Host,        ///< This host's architecture and ABI, and the CPU features the row names.
};

/// The memory cap of every row's stores: no multiple of any page size, so that a Capped layout is rounded.
constexpr auto MaxMemoryBytes = (uint64_t { 1 } << 20) + 1;

/// WasmtimeParity's layout, written out: 4 GiB reserved, a 32 MiB guard.
constexpr auto ParityLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                                               .guardBytes = uint64_t { 32 } << 20 };

/// Capped's layout for MaxMemoryBytes on 16 KiB pages, written out: the cap rounded up to 1 MiB + 16 KiB,
/// a 32 MiB guard.
constexpr auto CappedLayout =
    isoline::runtime::MemoryLayout { .reservationBytes = (uint64_t { 1 } << 20) + (uint64_t { 16 } << 10),
                                     .guardBytes = uint64_t { 32 } << 20 };

/// One setting of the table: an embedder's choices, which it turns into IdentityInputs and into an
/// EngineConfig alike, and the identity it must give, written out rather than computed, so that the
/// table checks identityOf() instead of repeating it.
struct SettingRow
{
    std::string_view name;                                        ///< For the report.
    ExecutionEngine engine = ExecutionEngine::Reference;          ///< The engine.
    ExecutionMode mode = ExecutionMode::Production;               ///< Its mode.
    Bounds bounds = Bounds::Explicit;                             ///< How it bounds-checks.
    LayoutRow layout = LayoutRow::WasmtimeParity;                 ///< The published layout, in guard mode.
    Cpu cpu = Cpu::Baseline;                                      ///< The CPU features named.
    Target expectedTarget = Target::Interpreted;                  ///< The target its identity names.
    std::optional<isoline::runtime::MemoryLayout> expectedLayout; ///< The layout its identity names.
    std::optional<Dispatch> expectedDispatch;                     ///< The dispatch its identity names.
};

/// Each engine, both modes, both bounds modes, both layout rows, a native and a baseline CPU.
constexpr auto SettingRows = std::to_array<SettingRow>({
    { "reference",
      ExecutionEngine::Reference,
      ExecutionMode::Production,
      Bounds::Explicit,
      LayoutRow::Capped,
      Cpu::Native,
      Target::Interpreted,
      std::nullopt,
      std::nullopt },
    { "reference deterministic guard",
      ExecutionEngine::Reference,
      ExecutionMode::Deterministic,
      Bounds::Guard,
      LayoutRow::Capped,
      Cpu::Baseline,
      Target::Interpreted,
      std::nullopt,
      std::nullopt },
    { "interpreter",
      ExecutionEngine::Interpreter,
      ExecutionMode::Production,
      Bounds::Explicit,
      LayoutRow::WasmtimeParity,
      Cpu::Baseline,
      Target::Interpreted,
      std::nullopt,
      Dispatch::Switch },
    { "interpreter deterministic guard",
      ExecutionEngine::Interpreter,
      ExecutionMode::Deterministic,
      Bounds::Guard,
      LayoutRow::WasmtimeParity,
      Cpu::Native,
      Target::Interpreted,
      std::nullopt,
      Dispatch::Switch },
    { "compiled native",
      ExecutionEngine::Compiled,
      ExecutionMode::Production,
      Bounds::Explicit,
      LayoutRow::Capped,
      Cpu::Native,
      Target::Host,
      std::nullopt,
      std::nullopt },
    { "compiled baseline",
      ExecutionEngine::Compiled,
      ExecutionMode::Production,
      Bounds::Explicit,
      LayoutRow::Capped,
      Cpu::Baseline,
      Target::Host,
      std::nullopt,
      std::nullopt },
    { "compiled deterministic native",
      ExecutionEngine::Compiled,
      ExecutionMode::Deterministic,
      Bounds::Explicit,
      LayoutRow::Capped,
      Cpu::Native,
      Target::Host,
      std::nullopt,
      std::nullopt },
    { "compiled deterministic baseline",
      ExecutionEngine::Compiled,
      ExecutionMode::Deterministic,
      Bounds::Explicit,
      LayoutRow::WasmtimeParity,
      Cpu::Baseline,
      Target::Host,
      std::nullopt,
      std::nullopt },
    { "compiled parity native",
      ExecutionEngine::Compiled,
      ExecutionMode::Production,
      Bounds::Guard,
      LayoutRow::WasmtimeParity,
      Cpu::Native,
      Target::Host,
      ParityLayout,
      std::nullopt },
    { "compiled capped native",
      ExecutionEngine::Compiled,
      ExecutionMode::Production,
      Bounds::Guard,
      LayoutRow::Capped,
      Cpu::Native,
      Target::Host,
      CappedLayout,
      std::nullopt },
    { "compiled deterministic capped baseline",
      ExecutionEngine::Compiled,
      ExecutionMode::Deterministic,
      Bounds::Guard,
      LayoutRow::Capped,
      Cpu::Baseline,
      Target::Host,
      CappedLayout,
      std::nullopt },
    { "compiled deterministic parity baseline",
      ExecutionEngine::Compiled,
      ExecutionMode::Deterministic,
      Bounds::Guard,
      LayoutRow::WasmtimeParity,
      Cpu::Baseline,
      Target::Host,
      ParityLayout,
      std::nullopt },
});

/// The CPU features @p row names, as the embedder reads them from @p probe.
[[nodiscard]] CpuFeatures cpuFeaturesOf(SettingRow const& row,
                                        isoline::execution::ICpuFeatureProbe const& probe)
{
    return row.cpu == Cpu::Native ? probe.features() : CpuFeatures {};
}

/// The layout @p row's guard mode uses, as the embedder computes it: the published row, the store's cap and
/// @p pages' page size; none for explicit checks.
[[nodiscard]] std::optional<isoline::runtime::MemoryLayout> layoutOf(
    SettingRow const& row, isoline::execution::IPageSizeProbe const& pages)
{
    if (row.bounds == Bounds::Explicit)
        return std::nullopt;
    return isoline::runtime::layoutOf(row.layout, MaxMemoryBytes, pages.pageSize());
}

/// The smallest module: the magic and the version, nothing else.
constexpr auto EmptyModule = std::to_array<std::byte>({ std::byte { 0x00 },
                                                        std::byte { 0x61 },
                                                        std::byte { 0x73 },
                                                        std::byte { 0x6d },
                                                        std::byte { 0x01 },
                                                        std::byte { 0x00 },
                                                        std::byte { 0x00 },
                                                        std::byte { 0x00 } });

/// The identity @p row must give, from its written-out columns: the proposals of Wasm 3.0 as the engine runs
/// them (the compiled engine those its compiler compiles), the guard and limits every row leaves at their
/// defaults, @p cpu's features for a native CPU, of them those a lowering reads (isoline#108).
[[nodiscard]] EngineIdentity expectedIdentityOf(SettingRow const& row,
                                                isoline::execution::ICpuFeatureProbe const& cpu)
{
    auto const interpreted = TargetDescription { .architecture = Architecture::X64,
                                                 .abi = OperatingSystemAbi::SystemV,
                                                 .features = CpuFeatures {} };
    auto const host =
        TargetDescription { .architecture = isoline::HostArchitecture.value_or(Architecture::X64),
                            .abi = isoline::HostOperatingSystemAbi,
                            .features = isoline::compiler::machine::readByLowering(cpuFeaturesOf(row, cpu)) };
    return EngineIdentity {
        .engine = row.engine,
        .mode = row.mode,
        // the compiled engine's are its compiler's part (all of Wasm 3.0 since P20b compiles garbage
        // collection)
        .features = row.engine == ExecutionEngine::Compiled
                        ? isoline::api::compiledPart(isoline::FeatureSet::wasm3())
                        : isoline::FeatureSet::wasm3(),
        .spectre = isoline::compiler::SpectreGuard::Enabled,
        .compileLimits = isoline::compiler::CompileLimits {},
        .target = row.expectedTarget == Target::Host ? host : interpreted,
        .guardLayout = row.expectedLayout,
        .dispatch = row.expectedDispatch,
        .rootPolicy = row.engine == ExecutionEngine::Compiled ? isoline::compiler::rootPolicyOf(row.mode)
                                                              : isoline::compiler::RootPolicy::AbstractStack,
        .collectorMoves = row.engine == ExecutionEngine::Compiled
                              ? isoline::garbagecollection::MovesObjects::Yes
                              : isoline::garbagecollection::MovesObjects::No,
        .objectLayoutVersion =
            row.engine == ExecutionEngine::Compiled ? isoline::garbagecollection::ObjectLayoutVersion : 0,
    };
}

} // namespace

TEST_CASE("Identity.engineAndEmbedderAgree")
{
    // P8 D1: an embedder that never constructs an engine (Contour's main process) builds IdentityInputs from
    // its raw settings (the proposals it asks for, its probes, the host's target and layout row, as
    // isoline_identity gives them) and identityOf() gives exactly the identity the row writes out. The engine
    // those settings configure (chooseEngine(), which narrows the proposals and lays guard pages out by the
    // host's row) has the identity the embedder computes from the same raw settings, and so does its loaded
    // module, where its engine runs code here. Guard mode's rows are checked on the configuration only: an
    // engine of them needs a fault handler, which EngineGuardPages_test builds.
    auto const cpu = std::make_shared<FullCpu const>();
    auto const pages = SixteenKiBPages {};
    auto provider = NoHandlerProvider {};
    auto const environment =
        EngineChoiceEnvironment { .cpuProbe = *cpu, .pageSizeProbe = pages, .faultHandlers = provider };
    auto const compiledRuns = isoline::api::bestExecutionEngine().engine == ExecutionEngine::Compiled;
    for (auto const& row: SettingRows)
    {
        CAPTURE(row.name);
        auto const embedderInputs = IdentityInputs {
            .engine = row.engine,
            .mode = row.mode,
            .features = isoline::FeatureSet::wasm3(),
            .target = isoline::api::hostTarget(cpuFeaturesOf(row, *cpu)),
            .guardLayout = layoutOf(row, pages),
            .dispatch = Dispatch::Switch,
        };
        CHECK(identityOf(embedderInputs) == expectedIdentityOf(row, *cpu));
        // The engine lays guard pages out by the host's row, for the default store's memory cap.
        auto const guardPages = row.engine == ExecutionEngine::Compiled && row.bounds == Bounds::Guard;
        auto ofEngine = embedderInputs;
        ofEngine.guardLayout =
            guardPages
                ? std::optional { isoline::runtime::layoutOf(isoline::api::hostLayoutRow(),
                                                             isoline::api::StoreLimits {}.maxMemoryBytes,
                                                             pages.pageSize()) }
                : std::nullopt;
        auto const embedder = identityOf(ofEngine);
        auto chosen = isoline::api::chooseEngine(
            EngineChoiceRequest {
                .features = isoline::FeatureSet::wasm3(),
                .engine = row.engine,
                .mode = row.mode,
                .bounds = guardPages ? BoundsChoice::GuardPages : BoundsChoice::Explicit,
                .cpuFeatures = row.cpu == Cpu::Native ? CpuFeatureChoice::Native : CpuFeatureChoice::Baseline,
                .dispatch = Dispatch::Switch,
            },
            environment);
        REQUIRE(chosen.has_value());
        CHECK(identityOf(chosen->inputs) == embedder);
        CHECK(chosen->config.identity() == embedder);
        if (guardPages)
            continue;
        auto config = std::move(chosen->config);
        config.cpuProbe = cpu;
        auto const engine = Engine { std::move(config) };
        CHECK(engine.identity() == embedder);
        if (row.engine == ExecutionEngine::Compiled && !compiledRuns)
            continue;
        auto const module = engine.load(EmptyModule);
        REQUIRE(module.has_value());
        CHECK(module->engine() == embedder);
    }
}

TEST_CASE("Identity.aCompiledEnginesProposalsAreItsCompilersPart")
{
    // identityOf() narrows a compiled engine's proposals to those its compiler compiles, as the engine's own
    // are: asked with Wasm 3.0 or with its compiled part, the identity is one. Since P20b Task 26 the
    // compiler compiles every feature, garbage collection included, so the compiled part of Wasm 3.0 is all
    // of it. An interpreter keeps them all too.
    auto inputs =
        IdentityInputs { .engine = ExecutionEngine::Compiled, .features = isoline::FeatureSet::wasm3() };
    auto const asked = identityOf(inputs);
    CHECK(asked.features == isoline::FeatureSet::wasm3());
    CHECK(asked.features == isoline::api::compiledPart(isoline::FeatureSet::wasm3()));
    inputs.features = isoline::api::compiledPart(isoline::FeatureSet::wasm3());
    CHECK(identityOf(inputs) == asked);
    inputs.engine = ExecutionEngine::Interpreter;
    inputs.features = isoline::FeatureSet::wasm3();
    CHECK(identityOf(inputs).features == isoline::FeatureSet::wasm3());
}

TEST_CASE("Identity.unreadCpuFeaturesLeaveTheKeyAlone")
{
    // isoline#108: a CPU feature no lowering reads (a LoweringUse::Unread row of CpuFeatureTable) changes no
    // generated code, so it is left out of a compiled engine's identity. Two hosts that differ only in it
    // share an artifact, and one compiled where it is runs where it is not. Since AVX-VNNI's VEX dot rows
    // (P5b D23) no x86-64 feature is unread; every one a lowering reads (SSE4.1; AVX-512 BW, VBMI and VNNI,
    // GFNI and AVX-VNNI) keys and gates.
    using isoline::compiler::machine::CpuFeature;
    using isoline::compiler::machine::LoweringUse;
    auto const targetWith = [](CpuFeatures features) {
        return TargetDescription { .architecture = Architecture::X64,
                                   .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV,
                                   .features = features };
    };
    auto const plain = CpuFeatures {}.with(CpuFeature::Sse41);
    auto const identityFor = [&](CpuFeatures features) {
        return identityOf(
            IdentityInputs { .engine = ExecutionEngine::Compiled, .target = targetWith(features) });
    };
    for (auto const& row: isoline::compiler::machine::CpuFeatureTable)
    {
        if (row.architecture != Architecture::X64 || plain.contains(row.feature))
            continue;
        CAPTURE(row.name);
        auto const wide = identityFor(plain.with(row.feature));
        CHECK((wide == identityFor(plain)) == (row.use == LoweringUse::Unread));
        CHECK(wide.target.features.contains(row.feature) == (row.use == LoweringUse::Read));
    }
    for (auto const feature: { CpuFeature::Avx512Bw,
                               CpuFeature::Avx512Vbmi,
                               CpuFeature::Avx512Vnni,
                               CpuFeature::Gfni,
                               CpuFeature::AvxVnni })
    {
        CAPTURE(std::to_underlying(feature));
        CHECK(identityFor(plain.with(feature)).target.features.contains(feature));
    }
    CHECK(identityFor(CpuFeatures {}) != identityFor(plain));

    auto const hostWith = [&](CpuFeatures features) {
        return isoline::api::HostFacts { .host = targetWith(features),
                                         .pageSize = 4096,
                                         .compiledFeatures = isoline::compiler::compiledFeatures() };
    };
    auto const lacking =
        isoline::api::checkIdentityRunnableHere(identityFor(plain), hostWith(CpuFeatures {}));
    REQUIRE_FALSE(lacking.has_value());
    CHECK(lacking.error().reason == isoline::api::PrecompiledRefusal::MissingCpuFeatures);
    // AVX-VNNI's code needs AVX-VNNI where it runs.
    auto const withVnni = identityFor(plain.with(CpuFeature::AvxVnni));
    CHECK_FALSE(isoline::api::checkIdentityRunnableHere(withVnni, hostWith(plain)).has_value());
    CHECK(isoline::api::checkIdentityRunnableHere(withVnni, hostWith(plain.with(CpuFeature::AvxVnni)))
              .has_value());
}

TEST_CASE("Identity.speculationBarrierKeysTheCompiledEngine")
{
    // Ruling 2026-12-12 (arm64's clamp without csdb): EngineConfig::speculationBarrier reaches the identity,
    // so a module loaded with csdb after each clamp never runs in a store of an engine without, nor shares
    // its cached artifact; the interpreters ignore it and keep the default.
    auto config = EngineConfig { .engine = ExecutionEngine::Compiled };
    REQUIRE(config.speculationBarrier == isoline::compiler::SpeculationBarrier::None);
    auto const none = config.identity();
    config.speculationBarrier = isoline::compiler::SpeculationBarrier::AfterClamp;
    auto const afterClamp = config.identity();
    CHECK(afterClamp != none);
    CHECK(afterClamp.speculationBarrier == isoline::compiler::SpeculationBarrier::AfterClamp);
    CHECK(isoline::api::compileConfigOf(afterClamp).speculationBarrier
          == isoline::compiler::SpeculationBarrier::AfterClamp);
    config.engine = ExecutionEngine::Interpreter;
    CHECK(config.identity().speculationBarrier == isoline::compiler::SpeculationBarrier::None);
}

TEST_CASE("Identity.rowContextEntryIsPartOfTheIdentity")
{
    // Ruling 2026-12-17 (a same-instance caller's context kept by default): EngineConfig::rowContextEntry
    // reaches the identity, so a module compiled to keep that context never runs in a store of an engine that
    // loads it, nor shares its cached artifact; the interpreters ignore it and keep the default,
    // SameInstanceKept.
    using isoline::compiler::RowContextEntry;
    auto config = EngineConfig { .engine = ExecutionEngine::Compiled };
    REQUIRE(config.rowContextEntry == RowContextEntry::SameInstanceKept);
    auto const kept = config.identity();
    config.rowContextEntry = RowContextEntry::AlwaysLoaded;
    auto const loaded = config.identity();
    CHECK(kept != loaded);
    CHECK(kept.rowContextEntry == RowContextEntry::SameInstanceKept);
    CHECK(isoline::api::compileConfigOf(kept).rowContextEntry == RowContextEntry::SameInstanceKept);
    CHECK(loaded.rowContextEntry == RowContextEntry::AlwaysLoaded);
    CHECK(isoline::api::compileConfigOf(loaded).rowContextEntry == RowContextEntry::AlwaysLoaded);
    CHECK(isoline::cache::encodeIdentity(kept) != isoline::cache::encodeIdentity(loaded));
    config.engine = ExecutionEngine::Interpreter;
    CHECK(config.identity().rowContextEntry == RowContextEntry::SameInstanceKept);
}

TEST_CASE("Identity.rootPolicyReachesTheCompile")
{
    // P20b Task 25: the compile a payload is decoded under takes its identity's root policy, its key row.
    auto identity = identityOf(IdentityInputs { .engine = ExecutionEngine::Compiled,
                                                .mode = ExecutionMode::Production,
                                                .features = isoline::FeatureSet::wasm3() });
    CHECK(isoline::api::compileConfigOf(identity).rootPolicy == isoline::compiler::RootPolicy::Live);
    identity.rootPolicy = isoline::compiler::RootPolicy::AbstractStack;
    CHECK(isoline::api::compileConfigOf(identity).rootPolicy == isoline::compiler::RootPolicy::AbstractStack);
}

TEST_CASE("Identity.hostTargetIsTheBuildsHost")
{
    // isoline_identity names this build's architecture and ABI, as the generated HostTarget.hpp does.
    auto const features =
        isoline::compiler::machine::featuresOf(isoline::HostArchitecture.value_or(Architecture::X64));
    auto const target = isoline::api::hostTarget(features);
    CHECK(target.architecture == isoline::HostArchitecture.value_or(InterpretedTarget.architecture));
    CHECK(target.abi == isoline::HostOperatingSystemAbi);
    CHECK(target.features == features);
}

TEST_CASE("Identity.interpretersAreCanonical")
{
    // An interpreting engine's code depends on no target, layout, guard or compile caps: whatever its inputs
    // name, its identity names InterpretedTarget, no layout and the defaults; only the interpreter keeps its
    // dispatch and whether it lowers debug code.
    auto const foreign = IdentityInputs {
        .engine = ExecutionEngine::Reference,
        .mode = ExecutionMode::Deterministic,
        .spectre = isoline::compiler::SpectreGuard::Disabled,
        .compileLimits = isoline::compiler::CompileLimits { .maxFunctionInstructions = 1 },
        .target = TargetDescription { .architecture = isoline::compiler::machine::Architecture::Arm64,
                                      .abi = isoline::compiler::machine::OperatingSystemAbi::Windows,
                                      .features =
                                          CpuFeatures {}.with(isoline::compiler::machine::CpuFeature::Cssc) },
        .guardLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                        .guardBytes = uint64_t { 1 } << 16 },
        .dispatch = isoline::interpreter::Dispatch::Threaded,
        .debugCode = isoline::runtime::DebugCode::Emitted,
    };
    auto const canonical = EngineIdentity {};
    for (auto const engine: { ExecutionEngine::Reference, ExecutionEngine::Interpreter })
    {
        auto inputs = foreign;
        inputs.engine = engine;
        auto const identity = identityOf(inputs);
        CHECK(identity.target == InterpretedTarget);
        CHECK_FALSE(identity.guardLayout.has_value());
        CHECK(identity.spectre == canonical.spectre);
        CHECK(identity.compileLimits == canonical.compileLimits);
        CHECK(identity.mode == ExecutionMode::Deterministic);
        auto plain = IdentityInputs { .engine = engine, .mode = ExecutionMode::Deterministic };
        plain.dispatch = foreign.dispatch;
        plain.debugCode = foreign.debugCode;
        CHECK(identityOf(plain) == identity);
    }
    auto interpreter = foreign;
    interpreter.engine = ExecutionEngine::Interpreter;
    CHECK(identityOf(interpreter).dispatch == isoline::interpreter::Dispatch::Threaded);
    CHECK_FALSE(identityOf(foreign).dispatch.has_value());
    CHECK(identityOf(interpreter).debugCode == isoline::runtime::DebugCode::Emitted);
    CHECK(identityOf(foreign).debugCode == isoline::runtime::DebugCode::Omitted);
    // The compiled engine keeps each of them.
    auto compiled = foreign;
    compiled.engine = ExecutionEngine::Compiled;
    auto const kept = identityOf(compiled);
    CHECK(kept.target == foreign.target);
    CHECK(kept.guardLayout == foreign.guardLayout);
    CHECK(kept.spectre == foreign.spectre);
    CHECK(kept.compileLimits == foreign.compileLimits);
    CHECK_FALSE(kept.dispatch.has_value());
    CHECK(kept.debugCode == isoline::runtime::DebugCode::Omitted);
}

TEST_CASE("PageSizeProbe.hostAgreesWithTheVirtualMemory")
{
    // The system's virtual memory reads its page size through the probe: the engine and an embedder that
    // never links it round layouts to the same page.
    auto const pageSize = isoline::execution::HostPageSizeProbe {}.pageSize();
    CHECK(std::has_single_bit(pageSize));
    CHECK(pageSize == isoline::platform::SystemVirtualMemory {}.pageSize());
}

TEST_CASE("CompileConfigOf.roundTrips")
{
    // P8 D2: the configuration a payload is decoded under is derived from the identity alone, and it names
    // exactly the engine that identity came from: an engine configured from it has that identity again.
    auto const cpu = FullCpu {};
    auto const pages = SixteenKiBPages {};
    for (auto const& row: SettingRows)
    {
        if (row.engine != ExecutionEngine::Compiled)
            continue;
        CAPTURE(row.name);
        auto const expected = expectedIdentityOf(row, cpu);
        auto const config = isoline::api::compileConfigOf(expected);
        auto engine = EngineConfig { .features = expected.features,
                                     .engine = ExecutionEngine::Compiled,
                                     .mode = config.mode,
                                     .cpuFeatures = config.target.features,
                                     .compile = config.limits,
                                     .spectre = config.spectre };
        CHECK(config.target == expected.target);
        if (config.boundsMode == isoline::compiler::BoundsMode::GuardPages)
            engine.guardPages = isoline::api::GuardPageMode { .layout = config.layout };
        CHECK(engine.identity() == expected);
        CHECK(layoutOf(row, pages).has_value()
              == (config.boundsMode == isoline::compiler::BoundsMode::GuardPages));
    }
}
