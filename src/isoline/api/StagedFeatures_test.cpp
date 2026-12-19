// SPDX-License-Identifier: Apache-2.0
//
// A Staged feature cannot reach the ahead-of-time cache or the object identity (P5b ruling 2026-12-09, "the
// landing PR's gate"). A Staged row of compiler::CompilerFeatureTable compiles inside the compiler, but P8's
// payload rows and loader checks for it land only with its flip (Decision D19), so nothing an embedder
// reaches may produce or accept compiled code of it: no compiled engine admits it, no identity, and so no
// cache key, names it, and an object of a module that uses it is refused. The admission and identity cases
// walk every row the engine does not offer, whatever its support short of Compiled, and the object case the
// Staged rows, the ones the compiler compiles, so the gate follows each row that is staged or flipped.
#include <core/Random.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/HostArchitecture.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineChoice.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/FaultHandlers.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/RunnableHere.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/IdentityEncoding.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/ObjectError.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/object/Payload.hpp>
#include <isoline/object/testing/CompiledSamples.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace api = isoline::api;
namespace cache = isoline::cache;
namespace execution = isoline::execution;
using isoline::Feature;
using isoline::FeatureSet;
using isoline::compiler::CompilerFeatureRow;
using isoline::compiler::CompilerFeatureTable;
using isoline::compiler::CompilerSupport;

namespace
{

/// A module that needs one feature: what a load of it with that feature off refuses, naming the feature.
struct FeatureSample
{
    Feature feature;      ///< The feature it needs.
    std::string_view wat; ///< Its text.
};

/// A sample of every feature the compiler does not offer, so that staging a row needs no edit here.
constexpr auto FeatureSamples = std::to_array<FeatureSample>({
    { .feature = Feature::Simd, .wat = "(module (func (result v128) (v128.const i64x2 1 2)))" },
    { .feature = Feature::RelaxedSimd,
      .wat = "(module (func (param v128 v128) (result v128)"
             " (i8x16.relaxed_swizzle (local.get 0) (local.get 1))))" },
    { .feature = Feature::TailCall, .wat = "(module (func $f) (func (return_call $f)))" },
    { .feature = Feature::TypedFunctionReferences,
      .wat = "(module (type $t (func)) (func $f (type $t)) (elem declare func $f)"
             " (func (call_ref $t (ref.func $f))))" },
    { .feature = Feature::WideArithmetic,
      .wat = "(module (func (param i64 i64 i64 i64) (result i64 i64)"
             " (i64.add128 (local.get 0) (local.get 1) (local.get 2) (local.get 3))))" },
    { .feature = Feature::Threads,
      .wat = "(module (memory 1 1 shared) (func (result i32) (i32.atomic.load (i32.const 0))))" },
    { .feature = Feature::GarbageCollection, .wat = "(module (type (struct (field i32))))" },
});

/// The features of CompilerFeatureTable's Staged rows that @p target lowers: compiled by the compiler there,
/// not offered by the engine. A row staged for the other target alone (#175) compiles nowhere here.
/// @param target The architecture the host's compiled engine generates code for.
/// @return The features, in table order.
[[nodiscard]] auto stagedFeatures(isoline::compiler::machine::Architecture target)
{
    return CompilerFeatureTable | std::views::filter([target](CompilerFeatureRow const& row) {
               return row.support == CompilerSupport::Staged && row.lowered.contains(target);
           })
           | std::views::transform(&CompilerFeatureRow::feature);
}

/// The features of every CompilerFeatureTable row but the Compiled ones, whatever their support: none is
/// offered by the engine.
/// @return The features, in table order.
[[nodiscard]] auto unofferedFeatures()
{
    return CompilerFeatureTable | std::views::filter([](CompilerFeatureRow const& row) {
               return row.support != CompilerSupport::Compiled;
           })
           | std::views::transform(&CompilerFeatureRow::feature);
}

/// The features of the CompilerFeatureTable rows a compiled engine's configuration may name though the engine
/// does not offer them: the Deferred ones (compiler::admittedFeatures()), refused by use.
/// @return The features, in table order.
[[nodiscard]] auto admittedUnofferedFeatures()
{
    return CompilerFeatureTable | std::views::filter([](CompilerFeatureRow const& row) {
               return row.support == CompilerSupport::Deferred;
           })
           | std::views::transform(&CompilerFeatureRow::feature);
}

/// The text of @p feature's sample (REQUIRE: FeatureSamples has one).
/// @param feature The feature.
/// @return The sample's text.
[[nodiscard]] std::string_view sampleOf(Feature feature)
{
    auto const sample = std::ranges::find(FeatureSamples, feature, &FeatureSample::feature);
    REQUIRE(sample != FeatureSamples.end());
    return sample->wat;
}

/// The bytes of the module @p wat (REQUIRE: it compiles).
/// @param wat The module's text.
/// @return Its bytes.
[[nodiscard]] std::vector<std::byte> wasmOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// What an embedder asks for to get @p feature: WebAssembly 3.0 with it, closed over its prerequisites.
/// @param feature The feature.
/// @return The proposals.
[[nodiscard]] constexpr FeatureSet asking(Feature feature) noexcept
{
    return FeatureSet::wasm3().with(feature).withPrerequisites();
}

/// A fault-handler provider that refuses: explicit bounds never ask for a handler.
class RefusingProvider final: public api::IFaultHandlerProvider
{
  public:
    [[nodiscard]] api::FaultHandlerResult handler() override
    {
        return std::unexpected { execution::FaultHandlerError::InstallRefused };
    }
};

/// What chooseEngine() reads: the host's probes, and a fault handler it never asks for (explicit bounds).
struct Host
{
    execution::HostCpuFeatureProbe cpu {}; ///< The running CPU's features.
    execution::HostPageSizeProbe pages {}; ///< The host's page size.
    RefusingProvider faults {};            ///< The process's fault handler.

    /// @return The environment over the members.
    [[nodiscard]] api::EngineChoiceEnvironment environment()
    {
        return api::EngineChoiceEnvironment { .cpuProbe = cpu,
                                              .pageSizeProbe = pages,
                                              .faultHandlers = faults };
    }
};

/// The compiled engine's configuration chooseEngine() gives an embedder asking for @p feature.
/// @param host What it reads.
/// @param feature The feature asked for.
/// @return The choice (REQUIRE: chosen).
[[nodiscard]] api::EngineChoice compiledChoice(Host& host, Feature feature)
{
    auto choice =
        api::chooseEngine(api::EngineChoiceRequest { .features = asking(feature) }, host.environment());
    REQUIRE(choice.has_value());
    return std::move(*choice);
}

/// The key the cases seal with.
[[nodiscard]] cache::MacKey const& sealingKey()
{
    static auto const key = cache::MacKey::generate(core::systemRandom());
    return key;
}

} // namespace

TEST_CASE("StagedFeatures.everyUnofferedFeatureHasASample")
{
    // Every row the engine does not offer has a sample, each a module every feature validates, so that a row
    // staged later is gated by the cases below without an edit.
    auto const reference = api::Engine { api::EngineConfig { .features = FeatureSet::all(),
                                                             .engine = api::ExecutionEngine::Reference } };
    for (auto const& row: CompilerFeatureTable)
    {
        if (row.support == CompilerSupport::Compiled)
            continue;
        CAPTURE(isoline::featureRow(row.feature).name);
        auto const loaded = reference.load(wasmOf(sampleOf(row.feature)));
        CHECK(loaded.has_value());
    }
}

TEST_CASE("StagedFeatures.noCompiledEngineAdmitsThem")
{
    // Engine's constructor requires its engine row's admission (EngineRow::admits), and chooseEngine(), where
    // an embedder's knobs become a configuration, narrows the proposals asked for to what the compiled engine
    // offers. A Deferred row's feature, which the compiler compiles nowhere, is the one the configuration may
    // name (compiler::admittedFeatures()): its modules are refused by use, as
    // deferredFeaturesAreRefusedByUse checks.
    auto host = Host {};
    auto const& compiled = *api::engines::rowOf(api::ExecutionEngine::Compiled);
    for (auto const feature: unofferedFeatures())
    {
        CAPTURE(isoline::featureRow(feature).name);
        CHECK_FALSE(api::compiledFeatures().has(feature));
        auto widened =
            api::EngineConfig { .features = api::compiledFeatures().with(feature).withPrerequisites(),
                                .engine = api::ExecutionEngine::Compiled };
        CHECK(compiled.admits(widened) == std::ranges::contains(admittedUnofferedFeatures(), feature));
        auto const choice = compiledChoice(host, feature);
        CHECK_FALSE(choice.config.features.has(feature));
        CHECK(compiled.admits(choice.config));
    }
}

TEST_CASE("StagedFeatures.deferredFeaturesAreRefusedByUse")
{
    // A compiled engine configured with a Deferred row's feature validates its modules and refuses them by
    // use (CompileRefused, UnsupportedFeature naming the feature) before any code is generated: nothing
    // reaches a payload.
    if (api::bestExecutionEngine().engine != api::ExecutionEngine::Compiled)
        SKIP("this host runs no compiled code");
    auto host = Host {};
    for (auto const feature: admittedUnofferedFeatures())
    {
        CAPTURE(isoline::featureRow(feature).name);
        // chooseEngine()'s configuration, which narrows the feature away, given it back.
        auto config = compiledChoice(host, feature).config;
        config.features = asking(feature);
        auto const engine = api::Engine { config };
        CHECK_FALSE(engine.identity().features.has(feature));
        auto const bytes = wasmOf(sampleOf(feature));
        auto const loaded = engine.load(bytes);
        REQUIRE_FALSE(loaded.has_value());
        auto const* const refused = std::get_if<api::CompileRefused>(&loaded.error());
        REQUIRE(refused != nullptr);
        CHECK(refused->error.code == isoline::compiler::CompileErrorCode::UnsupportedFeature);
        CHECK(refused->error.feature == std::optional { feature });
        auto const payload = engine.precompile(bytes);
        REQUIRE_FALSE(payload.has_value());
        CHECK(payload.error() == loaded.error());
    }
}

TEST_CASE("StagedFeatures.noIdentityOrCacheKeyNamesThem")
{
    // The identity is what an object's envelope carries and what its cache key hashes (P8 D1, D4): a compiled
    // engine's is its proposals' compiled part, so asking for a feature the engine does not offer or not is
    // one entry; and an identity that names one is one no engine has, which no verifier decodes and no engine
    // is rebuilt from.
    auto host = Host {};
    auto const source = cache::ModuleSource { cache::CoreModuleSource { .moduleHash = {} } };
    for (auto const feature: unofferedFeatures())
    {
        CAPTURE(isoline::featureRow(feature).name);
        auto const choice = compiledChoice(host, feature);
        auto const identity = api::identityOf(choice.inputs);
        CHECK_FALSE(identity.features.has(feature));
        CHECK(choice.config.identity() == identity);
        auto inputsWithout = choice.inputs;
        inputsWithout.features = asking(feature).without(feature);
        auto const without = api::identityOf(inputsWithout);
        CHECK(without == identity);
        CHECK(cache::deriveKey(sealingKey().id(), source, cache::buildIdentity(), identity)
              == cache::deriveKey(sealingKey().id(), source, cache::buildIdentity(), without));

        auto forged = identity;
        forged.features = identity.features.with(feature).withPrerequisites();
        CHECK_FALSE(cache::isCanonicalIdentity(forged));
        auto const decoded = cache::decodeIdentity(cache::encodeIdentity(forged));
        REQUIRE_FALSE(decoded.has_value());
        CHECK(decoded.error() == cache::ObjectError::BadIdentity);
        auto const rebuilt = api::chooseEngine(forged, api::LoadLimits {}, host.environment());
        REQUIRE_FALSE(rebuilt.has_value());
        CHECK(rebuilt.error().reason == api::EngineChoiceError::IdentityFeaturesNotCompiled);
    }
}

TEST_CASE("StagedFeatures.noCompiledEngineProducesOrAcceptsTheirCode")
{
    if (api::bestExecutionEngine().engine != api::ExecutionEngine::Compiled)
        SKIP("this host runs no compiled code");
    auto host = Host {};
    auto const* const offered = isoline::compiler::machine::offeredTargetRowOf(isoline::HostArchitecture);
    REQUIRE(offered != nullptr); // the host runs compiled code
    for (auto const feature: stagedFeatures(offered->architecture))
    {
        CAPTURE(isoline::featureRow(feature).name);
        auto const engine = api::Engine { compiledChoice(host, feature).config };
        auto const bytes = wasmOf(sampleOf(feature));

        // Neither a load nor a precompile gets a module of it past validation, so nothing is compiled, and
        // there is no payload to seal or store.
        auto const loaded = engine.load(bytes);
        REQUIRE_FALSE(loaded.has_value());
        // Relaxed SIMD's sample needs SIMD's vectors too, which no engine offers either: its load names SIMD.
        auto const refused = feature == Feature::RelaxedSimd ? Feature::Simd : feature;
        CHECK(api::requiredFeature(loaded.error()) == std::optional { refused });
        auto const payload = engine.precompile(bytes);
        REQUIRE_FALSE(payload.has_value());
        CHECK(payload.error() == loaded.error());

        // The compiler does compile it (the row is Staged, not Deferred), exactly as the engine would: sealed
        // under the engine's own identity, that code is still refused, as a load of its module is.
        auto const code =
            isoline::object::testing::compiled(sampleOf(feature), api::compileConfigOf(engine.identity()));
        auto const object = cache::sealObject(
            sealingKey(),
            cache::ObjectContents {
                .source = cache::CoreModuleSource { .moduleHash = cache::hashModule(bytes) },
                .identity = engine.identity(),
                .moduleBytes = bytes,
                .payload = isoline::object::encodePayload(code, cache::hashModule(bytes)) });
        auto const accepted = engine.loadPrecompiled(object, {});
        REQUIRE_FALSE(accepted.has_value());
        CHECK(accepted.error() == loaded.error());
    }
}
