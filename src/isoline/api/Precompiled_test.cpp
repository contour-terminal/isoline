// SPDX-License-Identifier: Apache-2.0
#include <core/Random.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/RunnableHere.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/detail/PrecompiledCode.hpp>
#include <isoline/api/testing/CompiledEngineDoubles.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/ModuleAccess.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/testing/SealWithBuild.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/RootPolicy.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/RequireGuardPages.hpp>
#include <isoline/object/Payload.hpp>
#include <isoline/object/PayloadError.hpp>
#include <isoline/object/testing/CompiledSamples.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/testing/ContextSlotSample.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::api::CallerModuleBytes;
using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::EngineIdentity;
using isoline::api::ExecutionEngine;
using isoline::api::LoadError;
using isoline::api::PrecompiledRefusal;
using isoline::api::PrecompiledRefused;
using isoline::api::testing::CountingCodeMemory;
using isoline::api::testing::FakeCpu;
using isoline::api::testing::ModuleAccess;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;

namespace
{

/// The bytes of the module @p wat.
[[nodiscard]] std::vector<std::byte> wasmOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// A module exporting add: [i32 i32] -> [i32].
constexpr auto AddModule = std::string_view {
    R"((module (func (export "add") (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1)))))"
};

/// Whether this host runs compiled code; a test of precompiled code skips where it does not.
void requireCompiledHost()
{
    if (isoline::api::bestExecutionEngine().engine != ExecutionEngine::Compiled)
        SKIP("this host runs no compiled code");
}

/// A compiled engine's configuration for the running CPU, sealing through @p memory.
[[nodiscard]] EngineConfig compiledConfig(std::shared_ptr<isoline::api::ICodeMemory> memory = nullptr)
{
    return EngineConfig { .features = isoline::api::compiledFeatures(),
                          .engine = ExecutionEngine::Compiled,
                          .cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features(),
                          .codeMemory = std::move(memory) };
}

/// The key the tests seal with.
[[nodiscard]] isoline::cache::MacKey const& sealingKey()
{
    static auto const key = isoline::cache::MacKey::generate(core::systemRandom());
    return key;
}

/// @p payload of @p identity, compiled from the core module @p moduleBytes for @p contextSlots, sealed.
[[nodiscard]] isoline::cache::VerifiedObject sealCore(
    EngineIdentity const& identity,
    std::span<std::byte const> moduleBytes,
    std::vector<std::byte> payload,
    std::vector<isoline::runtime::ContextSlotImport> contextSlots = {})
{
    return isoline::cache::sealObject(
        sealingKey(),
        isoline::cache::ObjectContents {
            .source =
                isoline::cache::CoreModuleSource { .moduleHash = isoline::cache::hashModule(moduleBytes),
                                                   .contextSlots = std::move(contextSlots) },
            .identity = identity,
            .moduleBytes = moduleBytes,
            .payload = std::move(payload) });
}

/// @p payload of @p identity, compiled from a component's first embedded core module, sealed.
[[nodiscard]] isoline::cache::VerifiedObject sealEmbedded(EngineIdentity const& identity,
                                                          std::vector<std::byte> payload)
{
    return isoline::cache::sealObject(
        sealingKey(),
        isoline::cache::ObjectContents {
            .source = isoline::cache::EmbeddedCoreModuleSource { .componentHash = {}, .ordinal = 0 },
            .identity = identity,
            .moduleBytes = {},
            .payload = std::move(payload) });
}

/// @p engine's payload of @p moduleBytes (REQUIRE: precompiled).
[[nodiscard]] std::vector<std::byte> precompiled(Engine const& engine, std::span<std::byte const> moduleBytes)
{
    auto payload = engine.precompile(moduleBytes);
    REQUIRE(payload.has_value());
    return std::move(*payload);
}

/// The precompiled refusal @p loaded failed with (REQUIRE: it failed so).
[[nodiscard]] PrecompiledRefused refusalOf(std::expected<isoline::api::Module, LoadError> const& loaded)
{
    REQUIRE_FALSE(loaded.has_value());
    auto const* const refused = std::get_if<PrecompiledRefused>(&loaded.error());
    REQUIRE(refused != nullptr);
    return *refused;
}

/// The result of @p function, a nullary export of @p instance, or the call's error: its trap included.
[[nodiscard]] std::expected<std::vector<isoline::api::Value>, isoline::api::CallError> resultsOf(
    isoline::api::Instance& instance, std::string_view function, std::size_t resultCount)
{
    auto const callee = instance.function(function);
    REQUIRE(callee.has_value());
    auto results = std::vector<isoline::api::Value>(resultCount);
    auto const called = instance.call(*callee, {}, results);
    if (!called)
        return std::unexpected { called.error() };
    return results;
}

/// add(2, 3) on @p engine's @p module.
[[nodiscard]] uint32_t addsTwoAndThree(Engine const& engine, isoline::api::Module const& module)
{
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto instance = store.instantiate(module, isoline::api::Imports {});
    REQUIRE(instance.has_value());
    auto const add = instance->function("add");
    REQUIRE(add.has_value());
    auto results = std::array<isoline::api::Value, 1> {};
    auto const arguments =
        std::array<isoline::api::Value, 2> { isoline::api::I32 { 2 }, isoline::api::I32 { 3 } };
    REQUIRE(instance->call(*add, arguments, results).has_value());
    return std::get<isoline::api::I32>(results[0]).bits;
}

/// A CPU feature of this host's architecture that is no baseline one.
[[nodiscard]] CpuFeature optionalFeature() noexcept
{
    return isoline::HostArchitecture == isoline::compiler::machine::Architecture::Arm64 ? CpuFeature::Cssc
                                                                                        : CpuFeature::Lzcnt;
}

/// @p value (an identity, or the host facts) with @p change applied.
template <typename Value, typename Change>
[[nodiscard]] Value changed(Value value, Change const& change)
{
    change(value);
    return value;
}

/// The code of @p payload, decoded for @p identity (REQUIRE: it decodes).
[[nodiscard]] isoline::object::DecodedPayload decoded(std::span<std::byte const> payload,
                                                      EngineIdentity const& identity)
{
    auto code = isoline::object::decodePayload(
        payload, isoline::api::compileConfigOf(identity), isoline::object::PayloadLimits {});
    REQUIRE(code.has_value());
    return std::move(*code);
}

/// @p engine's payload of @p moduleBytes and the proof that it validated them (REQUIRE: precompiled).
[[nodiscard]] isoline::api::PrecompiledModule precompiledWithProof(Engine const& engine,
                                                                   std::span<std::byte const> moduleBytes)
{
    auto precompiled = engine.precompileWithProof(moduleBytes);
    REQUIRE(precompiled.has_value());
    return std::move(*precompiled);
}

/// A @p T initialized from @p source as an rvalue: moved where @p T moves, copied where it is copy-only.
/// Generic on purpose: which constructor the rvalue selects is @p T's to decide and the test's to observe.
template <typename T>
[[nodiscard]] T initializedFromRvalue(T& source)
{
    return T { std::move(source) };
}

/// Assigns @p source to @p target as an rvalue: a move where @p T moves, a copy where it is copy-only.
template <typename T>
void assignFromRvalue(T& target, T& source)
{
    target = std::move(source);
}

/// A copy of @p sealed's bytes, verified with the key again, as a cache hands an object back.
[[nodiscard]] isoline::cache::VerifiedObject reverified(isoline::cache::VerifiedObject const& sealed)
{
    auto verified = isoline::cache::verifyObject(
        sealingKey(), std::vector<std::byte> { sealed.bytes().begin(), sealed.bytes().end() }, {});
    REQUIRE(verified.has_value());
    return std::move(*verified);
}

} // namespace

TEST_CASE("Precompiled.roundTripRuns")
{
    requireCompiledHost();
    auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Granted);
    auto const engine = Engine { compiledConfig(memory) };
    auto const module = wasmOf(AddModule);
    auto const payload = precompiled(engine, module);
    CHECK(memory->seals() == 0); // Compiled, never sealed.
    auto const sealed = sealCore(engine.identity(), module, payload);
    auto const verified = isoline::cache::verifyObject(
        sealingKey(), std::vector<std::byte> { sealed.bytes().begin(), sealed.bytes().end() }, {});
    REQUIRE(verified.has_value());
    auto const loaded = engine.loadPrecompiled(*verified, CallerModuleBytes {});
    REQUIRE(loaded.has_value());
    CHECK(memory->seals() == 1);
    CHECK(loaded->engine() == engine.identity());
    CHECK(addsTwoAndThree(engine, *loaded) == 5);
}

TEST_CASE("Precompiled.trustedChannelRuns")
{
    requireCompiledHost();
    auto const engine = Engine { compiledConfig() };
    auto const module = wasmOf(AddModule);
    auto const sealed = sealCore(engine.identity(), module, precompiled(engine, module));
    // The bytes as the channel delivers them: a copy, in the receiver's own vector.
    auto accepted = isoline::cache::acceptFromTrustedChannel(
        std::vector<std::byte> { sealed.bytes().begin(), sealed.bytes().end() }, {});
    REQUIRE(accepted.has_value());
    auto const loaded = engine.loadPrecompiled(*accepted, CallerModuleBytes {});
    REQUIRE(loaded.has_value());
    CHECK(addsTwoAndThree(engine, *loaded) == 5);
}

TEST_CASE("Precompiled.proofSkipsTheSecondValidation")
{
    requireCompiledHost();
    // The in-process route (isoline#58): the engine that compiled the module loads the object it sealed of it
    // with the proof, and the module is the one the precompile validated, not a second decode of its bytes.
    auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Granted);
    auto const engine = Engine { compiledConfig(memory) };
    auto const module = wasmOf(AddModule);
    auto const precompiled = precompiledWithProof(engine, module);
    CHECK(precompiled.payload == engine.precompile(module).value());
    CHECK(precompiled.proof.moduleHash() == isoline::cache::hashModule(module));
    CHECK(precompiled.proof.identity() == engine.identity());
    CHECK(precompiled.proof.limits() == engine.config().load);
    auto const sealed = sealCore(engine.identity(), module, precompiled.payload);
    auto const loaded = engine.loadPrecompiled(reverified(sealed), precompiled.proof, CallerModuleBytes {});
    REQUIRE(loaded.has_value());
    CHECK(ModuleAccess::validatedOf(*loaded) == ModuleAccess::validatedOf(precompiled.proof));
    CHECK(memory->seals() == 1);
    CHECK(addsTwoAndThree(engine, *loaded) == 5);
    // An embedded core module's object, its bytes the caller's: the same proof stands for them.
    auto const embedded = engine.loadPrecompiled(sealEmbedded(engine.identity(), precompiled.payload),
                                                 precompiled.proof,
                                                 CallerModuleBytes { module });
    REQUIRE(embedded.has_value());
    CHECK(ModuleAccess::validatedOf(*embedded) == ModuleAccess::validatedOf(precompiled.proof));
}

TEST_CASE("Precompiled.aMovedProofStillVouchesForItsModule")
{
    requireCompiledHost();
    // A proof is copy-only (#177 review): initializing or assigning from it as an rvalue copies, so the proof
    // it was "moved" from keeps its module and still loads, rather than passing every comparison with a null
    // module the load would dereference.
    auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Granted);
    auto const engine = Engine { compiledConfig(memory) };
    auto const module = wasmOf(AddModule);
    auto precompiled = precompiledWithProof(engine, module);
    auto const moved = initializedFromRvalue(precompiled.proof);
    auto assigned = precompiledWithProof(engine, module).proof;
    assignFromRvalue(assigned, precompiled.proof);
    auto const sealed = sealCore(engine.identity(), module, precompiled.payload);
    for (auto const* proof:
         std::to_array<isoline::api::ValidationProof const*>({ &precompiled.proof, &moved, &assigned }))
    {
        auto const loaded = engine.loadPrecompiled(reverified(sealed), *proof, CallerModuleBytes {});
        REQUIRE(loaded.has_value());
        CHECK(ModuleAccess::validatedOf(*loaded) == ModuleAccess::validatedOf(moved));
    }
}

TEST_CASE("Precompiled.withoutAProofValidatesInFull")
{
    requireCompiledHost();
    // An object from the cache (verified, no proof) and one from a trusted channel decode and validate their
    // module again: neither shares the precompile's validated module.
    auto const engine = Engine { compiledConfig() };
    auto const module = wasmOf(AddModule);
    auto const precompiled = precompiledWithProof(engine, module);
    auto const sealed = sealCore(engine.identity(), module, precompiled.payload);
    SECTION("from the cache")
    {
        auto const loaded = engine.loadPrecompiled(reverified(sealed), CallerModuleBytes {});
        REQUIRE(loaded.has_value());
        CHECK(ModuleAccess::validatedOf(*loaded) != ModuleAccess::validatedOf(precompiled.proof));
    }
    SECTION("from a trusted channel")
    {
        auto accepted = isoline::cache::acceptFromTrustedChannel(
            std::vector<std::byte> { sealed.bytes().begin(), sealed.bytes().end() }, {});
        REQUIRE(accepted.has_value());
        auto const loaded = engine.loadPrecompiled(*accepted, CallerModuleBytes {});
        REQUIRE(loaded.has_value());
        CHECK(ModuleAccess::validatedOf(*loaded) != ModuleAccess::validatedOf(precompiled.proof));
    }
    SECTION("under the loading engine's own decode limits")
    {
        // Decode limits are no part of the identity: an engine of the same identity that decodes less refuses
        // the cache's object as its own load refuses the module, which only a validation can tell.
        auto config = compiledConfig();
        config.load.decode.maxExports = 0;
        auto const narrow = Engine { config };
        REQUIRE(narrow.identity() == engine.identity());
        auto const loaded = narrow.loadPrecompiled(reverified(sealed), CallerModuleBytes {});
        REQUIRE_FALSE(loaded.has_value());
        CHECK(loaded.error() == narrow.load(module).error());
    }
}

TEST_CASE("Precompiled.refusesAProofOfAnotherModule")
{
    requireCompiledHost();
    auto const engine = Engine { compiledConfig() };
    auto const module = wasmOf(AddModule);
    auto const other = wasmOf(
        R"((module (func (export "add") (param i32 i32) (result i32) (i32.sub (local.get 0) (local.get 1)))))");
    auto const proof = precompiledWithProof(engine, module).proof;
    auto const sealed = sealCore(engine.identity(), other, precompiled(engine, other));
    CHECK(refusalOf(engine.loadPrecompiled(sealed, proof, CallerModuleBytes {})).reason
          == PrecompiledRefusal::ValidationProofMismatch);
    auto const embedded = sealEmbedded(engine.identity(), precompiled(engine, other));
    CHECK(refusalOf(engine.loadPrecompiled(embedded, proof, CallerModuleBytes { other })).reason
          == PrecompiledRefusal::ValidationProofMismatch);
}

TEST_CASE("Precompiled.refusesAProofOfAnotherEngine")
{
    requireCompiledHost();
    auto const module = wasmOf(AddModule);
    auto const loading = Engine { compiledConfig() };
    auto const sealed = sealCore(loading.identity(), module, precompiled(loading, module));
    SECTION("of another identity")
    {
        auto config = compiledConfig();
        config.spectre = isoline::compiler::SpectreGuard::Disabled;
        auto const other = Engine { config };
        REQUIRE(other.identity() != loading.identity());
        auto const proof = precompiledWithProof(other, module).proof;
        CHECK(refusalOf(loading.loadPrecompiled(sealed, proof, CallerModuleBytes {})).reason
              == PrecompiledRefusal::ValidationProofMismatch);
    }
    SECTION("of the same identity, validating under other limits")
    {
        auto config = compiledConfig();
        config.load.decode.maxBrTableSize = 1;
        auto const other = Engine { config };
        REQUIRE(other.identity() == loading.identity());
        auto const proof = precompiledWithProof(other, module).proof;
        CHECK(refusalOf(loading.loadPrecompiled(sealed, proof, CallerModuleBytes {})).reason
              == PrecompiledRefusal::ValidationProofMismatch);
    }
}

TEST_CASE("Precompiled.matchesAFreshLoad")
{
    requireCompiledHost();
    static constexpr auto Modules = std::to_array<std::string_view>({
        R"((module (func (export "answer") (result i32) (i32.const 42))))",
        R"((module (func (export "wide") (result i64) (i64.mul (i64.const 4294967296) (i64.const 3)))))",
        R"((module (func (export "half") (result f64) (f64.div (f64.const 1) (f64.const 2)))))",
        R"((module (memory 1) (data (i32.const 8) "\2a")
             (func (export "load") (result i32) (i32.load8_u (i32.const 8)))
             (func (export "outside") (result i32) (i32.load (i32.const 65535)))))",
        R"((module (global $g (mut i32) (i32.const 1))
             (func (export "bump") (result i32) (global.set $g (i32.add (global.get $g) (i32.const 1))) (global.get $g))))",
        R"((module (func $fib (param i32) (result i32)
               (if (result i32) (i32.lt_u (local.get 0) (i32.const 2)) (then (local.get 0))
                 (else (i32.add (call $fib (i32.sub (local.get 0) (i32.const 1)))
                                (call $fib (i32.sub (local.get 0) (i32.const 2)))))))
             (func (export "fib10") (result i32) (call $fib (i32.const 10)))))",
        R"((module (table 2 funcref) (type $t (func (result i32)))
             (func $one (result i32) (i32.const 1)) (func $two (result i32) (i32.const 2))
             (elem (i32.const 0) $one $two)
             (func (export "indirect") (result i32) (call_indirect (type $t) (i32.const 1)))))",
        R"((module (func (export "loop") (result i32) (local i32 i32)
             (loop $l (local.set 1 (i32.add (local.get 1) (local.get 0)))
               (br_if $l (i32.lt_u (local.tee 0 (i32.add (local.get 0) (i32.const 1))) (i32.const 100))))
             (local.get 1))))",
        R"((module (func (export "trap") (result i32) (unreachable))
             (func (export "divide") (result i32) (i32.div_s (i32.const 7) (i32.const 0)))))",
        R"((module (func (export "switch") (result i32)
             (block $b (block $a (br_table $a $b (i32.const 1))) (return (i32.const 10))) (i32.const 20))))",
        // An allocation before a tail call, a reference live across it: its out-of-line path, a safepoint
        // with that root, lies past the tail call's branch.
        R"((module (type $a (array (mut i32)))
             (func $first (param eqref (ref $a)) (result i32)
               (i32.add (i31.get_u (ref.cast (ref i31) (local.get 0)))
                        (array.get $a (local.get 1) (i32.const 0))))
             (func $wrap (param eqref) (result i32)
               (return_call $first (local.get 0) (array.new_fixed $a 1 (i32.const 5))))
             (func (export "wrapped") (result i32) (call $wrap (ref.i31 (i32.const 7))))))",
    });
    // The exports that trap, and how: the spec's own modules are run by the spec suite (tests/spec), not
    // reachable from this target, so the traps these hand-written modules end in are named here.
    auto const expectedTraps = std::map<std::string_view, isoline::runtime::TrapCode> {
        { "trap", isoline::runtime::TrapCode::Unreachable },
        { "divide", isoline::runtime::TrapCode::IntegerDivideByZero },
        { "outside", isoline::runtime::TrapCode::OutOfBoundsMemoryAccess },
    };
    auto const engine = Engine { compiledConfig() };
    // Every expected trap is checked: a module edit that renames an export must not drop its assertion.
    auto trapsChecked = std::size_t { 0 };
    for (auto const wat: Modules)
    {
        CAPTURE(wat);
        auto const bytes = wasmOf(wat);
        auto const fresh = engine.load(bytes);
        REQUIRE(fresh.has_value());
        auto const sealed = sealCore(engine.identity(), bytes, precompiled(engine, bytes));
        auto const loaded = engine.loadPrecompiled(sealed, CallerModuleBytes {});
        REQUIRE(loaded.has_value());
        REQUIRE(loaded->imports().size() == fresh->imports().size());
        REQUIRE(loaded->exports().size() == fresh->exports().size());
        auto allocator = isoline::api::HeapMemoryAllocator {};
        auto store = isoline::api::Store { engine, allocator };
        auto freshInstance = store.instantiate(*fresh, isoline::api::Imports {});
        auto loadedInstance = store.instantiate(*loaded, isoline::api::Imports {});
        REQUIRE(freshInstance.has_value());
        REQUIRE(loadedInstance.has_value());
        for (auto const index: std::views::iota(std::size_t { 0 }, fresh->exports().size()))
        {
            auto const& freshExport = fresh->exports()[index];
            auto const& loadedExport = loaded->exports()[index];
            CAPTURE(freshExport.name);
            CHECK(loadedExport.name == freshExport.name);
            CHECK(loadedExport.type.index() == freshExport.type.index());
            auto const* const type = std::get_if<isoline::api::FuncType const*>(&freshExport.type);
            if (type == nullptr || !(*type)->params.empty())
                continue;
            auto const results = (*type)->results.size();
            auto const fromLoaded = resultsOf(*loadedInstance, loadedExport.name, results);
            auto const fromFresh = resultsOf(*freshInstance, freshExport.name, results);
            // A trap is compared by its kind: two different traps are not the same outcome.
            CHECK(fromLoaded == fromFresh);
            if (auto const expectedTrap = expectedTraps.find(freshExport.name);
                expectedTrap != expectedTraps.end())
            {
                REQUIRE_FALSE(fromLoaded.has_value());
                auto const* const trap = std::get_if<isoline::runtime::Trap>(&fromLoaded.error().detail);
                REQUIRE(trap != nullptr);
                CHECK(trap->code == expectedTrap->second);
                ++trapsChecked;
            }
        }
    }
    CHECK(trapsChecked == expectedTraps.size());
}

TEST_CASE("Precompiled.crossInstanceRestoresContext")
{
    // P5b Decisions D6, D7 and D19, from the artifact: a module with cross-instance tail calls reloads its
    // context after every call (CompiledCode::contextReload, its own payload section), so a tail call into
    // another instance returns to its caller's caller with that caller's instance context, through a table, a
    // reference and a return_call of a Wasm import alike, and a hundred thousand return_call bounces between
    // the two instances keep the native stack constant. Both modules are loaded from sealed objects.
    requireCompiledHost();
    constexpr auto Theirs = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (global $mark (mut i32) (i32.const 2000))
  (table $bounce (export "bounce") 1 funcref)
  (func (export "theirs") (param i32) (result i32) (i32.add (local.get 0) (global.get $mark)))
  (func (export "down") (param i32) (result i32)
    (if (result i32) (i32.eqz (local.get 0)) (then (global.get $mark))
      (else (return_call_indirect $bounce (type $unary) (i32.sub (local.get 0) (i32.const 1)) (i32.const 0)))))
))" };
    constexpr auto Mine = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (import "theirs" "theirs" (func $theirs (type $unary)))
  (import "theirs" "down" (func $down (type $unary)))
  (import "theirs" "bounce" (table $bounce 1 funcref))
  (global $mine (mut i32) (i32.const 7))
  (table $t 1 funcref)
  (elem (table $t) (i32.const 0) func $theirs)
  (elem (table $bounce) (i32.const 0) func $ping)
  (elem declare func $theirs)
  (func $viaTable (param i32) (result i32)
    (return_call_indirect $t (type $unary) (local.get 0) (i32.const 0)))
  (func $viaReference (param i32) (result i32) (return_call_ref $unary (local.get 0) (ref.func $theirs)))
  (func $viaImport (param i32) (result i32) (return_call $theirs (local.get 0)))
  (func $ping (type $unary)
    (if (result i32) (i32.eqz (local.get 0)) (then (global.get $mine))
      (else (return_call $down (i32.sub (local.get 0) (i32.const 1))))))
  (func (export "table") (param i32) (result i32) (i32.add (call $viaTable (local.get 0)) (global.get $mine)))
  (func (export "reference") (param i32) (result i32)
    (i32.add (call $viaReference (local.get 0)) (global.get $mine)))
  (func (export "import") (param i32) (result i32) (i32.add (call $viaImport (local.get 0)) (global.get $mine)))
  (func (export "ping") (param i32) (result i32) (i32.add (call $ping (local.get 0)) (global.get $mine)))
))" };
    auto const engine = Engine { compiledConfig() };
    auto const fromArtifact = [&](std::string_view wat) {
        auto const bytes = wasmOf(wat);
        auto const sealed = sealCore(engine.identity(), bytes, precompiled(engine, bytes));
        auto loaded = engine.loadPrecompiled(reverified(sealed), CallerModuleBytes {});
        if (!loaded)
            FAIL(isoline::api::describe(loaded.error()));
        return *loaded;
    };
    auto const theirsModule = fromArtifact(Theirs);
    auto const mineModule = fromArtifact(Mine);
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto theirs = store.instantiate(theirsModule, isoline::api::Imports {});
    REQUIRE(theirs.has_value());
    auto imports = isoline::api::Imports {};
    for (auto const name: { "theirs", "down", "bounce" })
        imports.define("theirs", name, *theirs, name);
    auto mine = store.instantiate(mineModule, imports);
    REQUIRE(mine.has_value());
    auto const call = [&](std::string_view function, uint32_t argument) -> int64_t {
        auto const callee = mine->function(function);
        REQUIRE(callee.has_value());
        auto results = std::array<isoline::api::Value, 1> {};
        auto const arguments = std::array<isoline::api::Value, 1> { isoline::api::I32 { argument } };
        auto const called = mine->call(*callee, arguments, results);
        if (!called)
            return -1;
        return std::get<isoline::api::I32>(results[0]).bits;
    };
    for (auto const exported: { "table", "reference", "import" })
    {
        CAPTURE(exported);
        CHECK(call(exported, 1) == 1 + 2000 + 7);
    }
    // ping(n): n hops through return_call $down and return_call_indirect $bounce, ending in theirs or mine.
    CHECK(call("ping", 0) == 7 + 7);
    CHECK(call("ping", 1) == 2000 + 7);
    CHECK(call("ping", 100'000) == 7 + 7);
}

TEST_CASE("Cache.roundTripsAtomicCode")
{
    // Compiled atomics survive the AOT object: their traps (an atomic past the length, an unaligned one), the
    // wait and notify stubs they call and the shared memory they reach run from a sealed object as from a
    // fresh load, under the identity that names Threads and the observer polls. In explicit mode both traps
    // are inline checks; in guard mode the one past the length is a fault site, which the sealed object's
    // registration must name as a shared memory's; with the observer polls emitted, the code polls.
    requireCompiledHost();
    enum class Mode : uint8_t
    {
        Explicit,
        GuardPages,
        ObserverPollsEmitted,
    };
    auto const mode = GENERATE(Mode::Explicit, Mode::GuardPages, Mode::ObserverPollsEmitted);
    CAPTURE(std::to_underlying(mode));
    auto config = compiledConfig();
    if (mode == Mode::GuardPages)
    {
        isoline::execution::testing::requireGuardPageCode();
        config.guardPages = isoline::api::GuardPageMode {
            .layout = isoline::runtime::layoutOf(isoline::runtime::LayoutRow::WasmtimeParity,
                                                 uint64_t { 1 } << 20,
                                                 isoline::platform::SystemVirtualMemory {}.pageSize()),
            .faultHandler = isoline::api::testing::sharedFaultHandler(),
        };
    }
    if (mode == Mode::ObserverPollsEmitted)
        config.observerPolls = isoline::compiler::ObserverPolls::Emitted;
    static constexpr auto Atomics = std::string_view { R"((module (memory 1 2 shared)
  (func (export "add") (result i32) (drop (i32.atomic.rmw.add (i32.const 8) (i32.const 5)))
                                    (i32.atomic.rmw.add (i32.const 8) (i32.const 2)))
  (func (export "exchange") (result i64) (drop (i64.atomic.rmw.cmpxchg (i32.const 16) (i64.const 0) (i64.const 9)))
                                         (i64.atomic.load (i32.const 16)))
  (func (export "notify") (result i32) (memory.atomic.notify (i32.const 8) (i32.const 1)))
  (func (export "notEqual") (result i32) (memory.atomic.wait32 (i32.const 8) (i32.const 1) (i64.const 0)))
  (func (export "grown") (result i32) (drop (memory.grow (i32.const 1)))
                                      (i32.atomic.store (i32.const 65536) (i32.const 3))
                                      (i32.atomic.load (i32.const 65536)))
  (func (export "outside") (result i32) (i32.atomic.load (i32.const 131072)))
  (func (export "unaligned") (result i32) (i32.atomic.load (i32.const 2))))
)" };
    auto const engine = Engine { std::move(config) };
    REQUIRE(engine.config().features.has(isoline::Feature::Threads));
    auto const bytes = wasmOf(Atomics);
    auto const sealed = sealCore(engine.identity(), bytes, precompiled(engine, bytes));
    auto const verified = isoline::cache::verifyObject(
        sealingKey(), std::vector<std::byte> { sealed.bytes().begin(), sealed.bytes().end() }, {});
    REQUIRE(verified.has_value());
    CHECK(verified->view().identity == engine.identity());
    auto const loaded = engine.loadPrecompiled(*verified, CallerModuleBytes {});
    REQUIRE(loaded.has_value());
    auto const fresh = engine.load(bytes);
    REQUIRE(fresh.has_value());

    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto loadedInstance = store.instantiate(*loaded, isoline::api::Imports {});
    auto freshInstance = store.instantiate(*fresh, isoline::api::Imports {});
    REQUIRE(loadedInstance.has_value());
    REQUIRE(freshInstance.has_value());
    auto const trapOf = [](auto const& outcome) -> std::optional<isoline::runtime::TrapCode> {
        if (outcome.has_value())
            return std::nullopt;
        auto const* const trap = std::get_if<isoline::runtime::Trap>(&outcome.error().detail);
        return trap == nullptr ? std::nullopt : std::optional { trap->code };
    };
    using isoline::api::I32;
    using isoline::api::I64;
    using isoline::api::Value;
    auto const expected = std::to_array<std::pair<std::string_view, std::optional<Value>>>({
        { "add", Value { I32 { 5 } } },
        { "exchange", Value { I64 { 9 } } },
        { "notify", Value { I32 { 0 } } },
        { "notEqual", Value { I32 { 1 } } },
        { "grown", Value { I32 { 3 } } },
        { "outside", std::nullopt },
        { "unaligned", std::nullopt },
    });
    for (auto const& [name, value]: expected)
    {
        CAPTURE(name);
        auto const fromLoaded = resultsOf(*loadedInstance, name, 1);
        auto const fromFresh = resultsOf(*freshInstance, name, 1);
        CHECK(fromLoaded == fromFresh);
        if (value)
        {
            REQUIRE(fromLoaded.has_value());
            CHECK(fromLoaded->front() == *value);
        }
    }
    CHECK(trapOf(resultsOf(*loadedInstance, "outside", 1))
          == isoline::runtime::TrapCode::OutOfBoundsMemoryAccess);
    CHECK(trapOf(resultsOf(*loadedInstance, "unaligned", 1)) == isoline::runtime::TrapCode::UnalignedAtomic);
}

TEST_CASE("Precompiled.refusesAnotherIdentity")
{
    requireCompiledHost();
    auto const module = wasmOf(AddModule);
    SECTION("an object of another engine's Spectre guard")
    {
        auto const enabled = Engine { compiledConfig() };
        auto disabledConfig = compiledConfig();
        disabledConfig.spectre = isoline::compiler::SpectreGuard::Disabled;
        auto const disabled = Engine { disabledConfig };
        auto const sealed = sealCore(enabled.identity(), module, precompiled(enabled, module));
        CHECK(refusalOf(disabled.loadPrecompiled(sealed, {})).reason == PrecompiledRefusal::IdentityMismatch);
        CHECK(enabled.loadPrecompiled(sealed, {}).has_value());
    }
    SECTION("an identity of another mode, guard layout or ABI, refused before its payload is decoded")
    {
        // The payload is no payload at all: decoded under the identity's configuration, it would be
        // PayloadMalformed. The identity is refused first, so nothing is decoded under a configuration not
        // the engine's.
        auto const engine = Engine { compiledConfig() };
        auto const other = GENERATE(
            changed(EngineIdentity {}, [](EngineIdentity&) {}),
            changed(Engine { compiledConfig() }.identity(),
                    [](EngineIdentity& identity) {
                        // Its root policy is its mode's, or the identity is no engine's (P20b Task 25).
                        identity.mode = isoline::api::ExecutionMode::Deterministic;
                        identity.rootPolicy = isoline::compiler::rootPolicyOf(identity.mode);
                    }),
            changed(Engine { compiledConfig() }.identity(),
                    [](EngineIdentity& identity) {
                        identity.guardLayout =
                            isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 32,
                                                             .guardBytes = uint64_t { 32 } << 20 };
                    }),
            changed(Engine { compiledConfig() }.identity(), [](EngineIdentity& identity) {
                identity.target.abi =
                    identity.target.abi == isoline::compiler::machine::OperatingSystemAbi::Windows
                        ? isoline::compiler::machine::OperatingSystemAbi::SystemV
                        : isoline::compiler::machine::OperatingSystemAbi::Windows;
            }));
        auto const sealed = sealCore(other, module, std::vector { std::byte { 0xFF } });
        CHECK(refusalOf(engine.loadPrecompiled(sealed, {})).reason == PrecompiledRefusal::IdentityMismatch);
    }
}

TEST_CASE("Precompiled.refusesFeaturesTheCpuLacks")
{
    requireCompiledHost();
    // The object and the engine name a feature; the CPU the engine runs on lacks it.
    auto const feature = CpuFeatures {}.with(optionalFeature());
    auto config = compiledConfig();
    config.cpuFeatures = feature;
    config.cpuProbe = std::make_shared<FakeCpu const>(feature);
    auto const compiling = Engine { config };
    auto const module = wasmOf(AddModule);
    auto const sealed = sealCore(compiling.identity(), module, precompiled(compiling, module));
    auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Granted);
    config.cpuProbe = std::make_shared<FakeCpu const>(CpuFeatures {});
    config.codeMemory = memory;
    auto const loading = Engine { config };
    REQUIRE(loading.identity() == compiling.identity());
    auto const loaded = loading.loadPrecompiled(sealed, {});
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error()
          == LoadError { isoline::api::EngineUnavailable {
              isoline::api::EngineUnavailableReason::MissingCpuFeatures } });
    CHECK(memory->seals() == 0);
}

TEST_CASE("Precompiled.refusesAnotherBuild")
{
    requireCompiledHost();
    auto const engine = Engine { compiledConfig() };
    auto const module = wasmOf(AddModule);
    auto otherBuild = isoline::cache::buildIdentity();
    otherBuild.value[0] ^= std::byte { 1 };
    auto const sealed = isoline::cache::testing::sealObjectWithBuild(
        sealingKey(),
        isoline::cache::ObjectContents {
            .source = isoline::cache::CoreModuleSource { .moduleHash = isoline::cache::hashModule(module) },
            .identity = engine.identity(),
            .moduleBytes = module,
            .payload = precompiled(engine, module) },
        otherBuild);
    CHECK(refusalOf(engine.loadPrecompiled(sealed, {})).reason == PrecompiledRefusal::WrongBuild);
}

TEST_CASE("Precompiled.refusesModulesPastTheLoadLimit")
{
    requireCompiledHost();
    // The module limit is the loading engine's own, not part of the identity: the object seals as it is.
    auto const compiling = Engine { compiledConfig() };
    auto const module = wasmOf(AddModule);
    auto const sealed = sealCore(compiling.identity(), module, precompiled(compiling, module));
    auto config = compiledConfig();
    config.load.maxModuleBytes = module.size() - 1;
    auto const loading = Engine { config };
    auto const loaded = loading.loadPrecompiled(sealed, {});
    REQUIRE_FALSE(loaded.has_value());
    auto const* const tooLarge = std::get_if<isoline::api::ModuleTooLarge>(&loaded.error());
    REQUIRE(tooLarge != nullptr);
    CHECK(tooLarge->bytes == module.size());
    CHECK(tooLarge->limit == module.size() - 1);
}

TEST_CASE("Precompiled.refusesMalformedPayloads")
{
    requireCompiledHost();
    auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Granted);
    auto const engine = Engine { compiledConfig(memory) };
    auto const module = wasmOf(AddModule);
    auto const payload = precompiled(engine, module);
    SECTION("a truncated payload")
    {
        auto truncated = payload;
        truncated.pop_back();
        auto const refused =
            refusalOf(engine.loadPrecompiled(sealCore(engine.identity(), module, truncated), {}));
        CHECK(refused.reason == PrecompiledRefusal::PayloadMalformed);
        CHECK(refused.payload == isoline::object::PayloadError::Truncated);
    }
    SECTION("an offset outside the code")
    {
        auto code = decoded(payload, engine.identity());
        code.code.functionOffsets.front() = code.code.codeBytes + 64;
        auto const defective = isoline::object::encodePayload(code.code, code.moduleHash);
        auto const refused =
            refusalOf(engine.loadPrecompiled(sealCore(engine.identity(), module, defective), {}));
        CHECK(refused.reason == PrecompiledRefusal::StructureInvalid);
        CHECK(refused.payload == isoline::object::PayloadError::OffsetOutOfCode);
    }
    SECTION("exception records the structure checks refuse (P5b D19)")
    {
        // A handler in code that keeps no context slot, whose catch clauses the unwinder could not match, and
        // a stack-map slot no map names: both well-formed rows, refused for what they claim.
        auto withHandler = decoded(payload, engine.identity());
        withHandler.code.handlers.push_back({ .labelDepth = 1,
                                              .parent = isoline::compiler::NoHandler,
                                              .clausesBegin = 0,
                                              .clausesCount = 0 });
        auto withSlot = decoded(payload, engine.identity());
        withSlot.code.stackMapSlots.push_back(-16);
        auto const rows =
            std::to_array<std::pair<isoline::object::DecodedPayload const*, isoline::object::PayloadError>>({
                { &withHandler, isoline::object::PayloadError::ValueMismatch },
                { &withSlot, isoline::object::PayloadError::CountMismatch },
            });
        for (auto const& [code, error]: rows)
        {
            auto const defective = isoline::object::encodePayload(code->code, code->moduleHash);
            auto const refused =
                refusalOf(engine.loadPrecompiled(sealCore(engine.identity(), module, defective), {}));
            CHECK(refused.reason == PrecompiledRefusal::StructureInvalid);
            CHECK(refused.payload == error);
        }
    }
    SECTION("tail code offsets the structure check refuses (P5b D19)")
    {
        // A dispatch row's tailCode is entered by an indirect branch: an offset at its function's own entry,
        // outside every function, or inside a frame rather than at one's start is refused, never bound.
        auto const decodedCode = decoded(payload, engine.identity());
        if (decodedCode.code.tailCodeOffsets.empty())
            SKIP("the host's backend gives its functions no tail entries");
        auto atEntry = decodedCode;
        atEntry.code.tailCodeOffsets.front() = atEntry.code.functionOffsets.front();
        auto pastCode = decodedCode;
        pastCode.code.tailCodeOffsets.front() = pastCode.code.trampolineOffset;
        auto insideFrame = decodedCode;
        insideFrame.code.tailCodeOffsets.front() += 4;
        auto const rows =
            std::to_array<std::pair<isoline::object::DecodedPayload const*, isoline::object::PayloadError>>({
                { &atEntry, isoline::object::PayloadError::OffsetOutOfCode },
                { &pastCode, isoline::object::PayloadError::OffsetOutOfCode },
                { &insideFrame, isoline::object::PayloadError::FrameMismatch },
            });
        for (auto const& [code, error]: rows)
        {
            auto const defective = isoline::object::encodePayload(code->code, code->moduleHash);
            auto const refused =
                refusalOf(engine.loadPrecompiled(sealCore(engine.identity(), module, defective), {}));
            CHECK(refused.reason == PrecompiledRefusal::StructureInvalid);
            CHECK(refused.payload == error);
        }
    }
    SECTION("a payload compiled from another module than the envelope's")
    {
        auto code = decoded(payload, engine.identity());
        code.moduleHash[0] ^= std::byte { 1 };
        auto const other = isoline::object::encodePayload(code.code, code.moduleHash);
        CHECK(refusalOf(engine.loadPrecompiled(sealCore(engine.identity(), module, other), {})).reason
              == PrecompiledRefusal::ModuleBytesMismatch);
    }
    SECTION("code past the artifact cap of the engine's compile limits")
    {
        // Well-formed code, compiled under the default caps, sealed for an engine whose caps are far
        // smaller: the identity is that engine's, so only the cap on the code's size can refuse it.
        auto config = compiledConfig(memory);
        config.compile.artifactBytesFloor = 1;
        config.compile.artifactBytesCeiling = 1;
        config.compile.artifactBytesPerMemoryAccess = 0;
        auto const narrow = Engine { config };
        auto const loaded = narrow.loadPrecompiled(sealCore(narrow.identity(), module, payload), {});
        REQUIRE_FALSE(loaded.has_value());
        CAPTURE(isoline::api::describe(loaded.error()));
        auto const* const refused = std::get_if<isoline::api::CompileRefused>(&loaded.error());
        REQUIRE(refused != nullptr);
        CHECK(refused->error.code == isoline::compiler::CompileErrorCode::ArtifactTooLarge);
        CHECK(refused->error.requested > refused->error.limit);
    }
    CHECK(memory->seals() == 0);
}

TEST_CASE("Precompiled.capsEachFunctionOnItsOwn")
{
    // One function past its own cap, while the module's code stays far under the sum of every function's cap:
    // a module-wide bound would let it through, the compile would not have.
    requireCompiledHost();
    auto wat = std::string { R"((module (func (export "big") (param i32) (result i32))" };
    for (auto const step: std::views::iota(0, 400))
        wat += std::format(" (local.set 0 (i32.mul (i32.add (local.get 0) (i32.const {})) (local.get 0)))",
                           step);
    wat += R"( (local.get 0)) (func (export "small") (result i32) (i32.const 1))))";
    auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Granted);
    auto const engine = Engine { compiledConfig(memory) };
    auto const module = wasmOf(wat);
    auto const payload = precompiled(engine, module);
    auto const code = decoded(payload, engine.identity()).code;
    REQUIRE(code.functionOffsets.size() == 2);
    auto const bytesOf = [&](std::size_t function) {
        auto const functionEnd = function + 1 < code.functionOffsets.size()
                                     ? code.functionOffsets[function + 1]
                                     : code.trampolineOffset;
        auto const adapterEnd =
            function + 1 < code.adapterOffsets.size() ? code.adapterOffsets[function + 1] : code.codeBytes;
        return uint64_t { functionEnd - code.functionOffsets[function] }
               + (adapterEnd - code.adapterOffsets[function]);
    };
    auto const padding = isoline::compiler::ArtifactPaddingBytes;
    // Every function and the trampoline fit the narrowed cap but the big one, which exceeds it by a byte.
    auto const cap = bytesOf(0) - padding - 1;
    REQUIRE(bytesOf(1) <= cap);
    REQUIRE(code.adapterOffsets.front() - code.trampolineOffset <= cap);
    auto config = compiledConfig(memory);
    config.compile.artifactBytesFloor = cap;
    config.compile.artifactBytesCeiling = cap;
    config.compile.artifactBytesPerMemoryAccess = 0;
    auto const narrow = Engine { config };
    // The module's total is far under what the per-function caps sum to.
    REQUIRE(code.codeBytes < 2 * cap);
    auto const loaded = narrow.loadPrecompiled(sealCore(narrow.identity(), module, payload), {});
    REQUIRE_FALSE(loaded.has_value());
    auto const* const refused = std::get_if<isoline::api::CompileRefused>(&loaded.error());
    REQUIRE(refused != nullptr);
    CHECK(refused->error.code == isoline::compiler::CompileErrorCode::ArtifactTooLarge);
    CHECK(refused->error.function == 0);
    CHECK(refused->error.limit == cap + padding);
    CHECK(refused->error.requested == bytesOf(0));
    CHECK(memory->seals() == 0);
}

TEST_CASE("Precompiled.refusesAnInvalidEmbeddedModule")
{
    requireCompiledHost();
    // Module bytes that fail validation, sealed with a payload claiming to be compiled from them: the
    // loader validates the module again, and refuses as a load of those bytes would.
    auto const engine = Engine { compiledConfig() };
    auto const valid = wasmOf(AddModule);
    auto const invalid = wasmOf(R"((module (func (result i32) (i32.add (i32.const 1)))))");
    auto code = decoded(precompiled(engine, valid), engine.identity());
    auto const payload = isoline::object::encodePayload(code.code, isoline::cache::hashModule(invalid));
    auto const loaded = engine.loadPrecompiled(sealCore(engine.identity(), invalid, payload), {});
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error() == engine.load(invalid).error());
    CHECK(std::holds_alternative<isoline::api::ValidationError>(loaded.error()));
}

TEST_CASE("Precompiled.refusesAnotherModulesBytes")
{
    requireCompiledHost();
    auto const engine = Engine { compiledConfig() };
    auto const module = wasmOf(AddModule);
    auto const other = wasmOf(
        R"((module (func (export "add") (param i32 i32) (result i32) (i32.sub (local.get 0) (local.get 1)))))");
    auto const payload = precompiled(engine, module);
    auto const embedded = sealEmbedded(engine.identity(), payload);
    CHECK(refusalOf(engine.loadPrecompiled(embedded, CallerModuleBytes { other })).reason
          == PrecompiledRefusal::ModuleBytesMismatch);
    CHECK(refusalOf(engine.loadPrecompiled(embedded, CallerModuleBytes {})).reason
          == PrecompiledRefusal::ModuleBytesMismatch);
    auto const loaded = engine.loadPrecompiled(embedded, CallerModuleBytes { module });
    REQUIRE(loaded.has_value());
    CHECK(addsTwoAndThree(engine, *loaded) == 5);
    auto const core = sealCore(engine.identity(), module, payload);
    CHECK(refusalOf(engine.loadPrecompiled(core, CallerModuleBytes { module })).reason
          == PrecompiledRefusal::UnexpectedModuleBytes);
}

TEST_CASE("Precompiled.compileErrorsAreLoadErrors")
{
    requireCompiledHost();
    // The compile's own refusals reach precompile() as the load's: the budget is an implementation limit,
    // a refused identity is not.
    auto config = compiledConfig();
    config.load.maxCompileBytes = 1'024;
    auto const payload = Engine { config }.precompile(wasmOf(AddModule));
    REQUIRE_FALSE(payload.has_value());
    CHECK(std::holds_alternative<isoline::api::CompileLimitExceeded>(payload.error()));
    CHECK(isoline::api::isImplementationLimit(payload.error()));
    CHECK_FALSE(isoline::api::isImplementationLimit(
        LoadError { PrecompiledRefused { .reason = PrecompiledRefusal::NotCompiledEngine } }));
}

TEST_CASE("Precompiled.interpreterEnginesRefuse")
{
    auto const module = wasmOf(AddModule);
    for (auto const kind: { ExecutionEngine::Reference, ExecutionEngine::Interpreter })
    {
        auto const engine = Engine { EngineConfig { .engine = kind } };
        auto const payload = engine.precompile(module);
        REQUIRE_FALSE(payload.has_value());
        CHECK(payload.error()
              == LoadError { PrecompiledRefused { .reason = PrecompiledRefusal::NotCompiledEngine } });
        auto const sealed = sealCore(engine.identity(), module, std::vector { std::byte { 0 } });
        CHECK(refusalOf(engine.loadPrecompiled(sealed, {})).reason == PrecompiledRefusal::NotCompiledEngine);
    }
}

TEST_CASE("Precompiled.guardCodeNeedsAFaultHandler")
{
    // Guard-page code on an engine without a fault handler: a refusal, before any seal, where
    // CompiledModuleCode would require one. No engine of a guard identity lacks one, so the shared route is
    // driven directly.
    isoline::execution::testing::requireGuardPageCode();
    auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Granted);
    auto config = compiledConfig(memory);
    auto const module = isoline::execution::testing::moduleOf(
        R"((module (memory 1) (func (export "load") (result i32) (i32.load (i32.const 0)))))");
    auto const code = isoline::object::testing::compiled(
        *module,
        isoline::object::testing::configOf(*isoline::HostArchitecture,
                                           isoline::HostOperatingSystemAbi,
                                           isoline::compiler::BoundsMode::GuardPages));
    auto const sealed = isoline::api::engines::sealedCodeOf(isoline::api::engines::SealedCodeInput {
        .module = *module,
        .config = config,
        .code = std::make_shared<isoline::compiler::CompiledCode>(code),
        .memory = *memory,
        .sealed = nullptr,
        .profiler = nullptr,
    });
    REQUIRE_FALSE(sealed.has_value());
    CHECK(sealed.error()
          == LoadError { PrecompiledRefused { .reason = PrecompiledRefusal::FaultHandlerMissing } });
    CHECK(memory->seals() == 0);
}

TEST_CASE("Precompiled.sealedCodeReportsAMemoryThatRefusesToSeal")
{
    // The code held in bytes is sealed through the engine's code memory; a memory that refuses is an
    // EngineUnavailable, as a value, and the bytes stay where they were.
    requireCompiledHost();
    auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Refused);
    auto const config = compiledConfig(memory);
    auto const module =
        isoline::execution::testing::moduleOf(R"((module (func (export "one") (result i32) (i32.const 1))))");
    auto const code = std::make_shared<isoline::compiler::CompiledCode>(isoline::object::testing::compiled(
        *module,
        isoline::object::testing::configOf(*isoline::HostArchitecture,
                                           isoline::HostOperatingSystemAbi,
                                           isoline::compiler::BoundsMode::Explicit)));
    auto const sealed = isoline::api::engines::sealedCodeOf(isoline::api::engines::SealedCodeInput {
        .module = *module,
        .config = config,
        .code = code,
        .memory = *memory,
        .sealed = nullptr,
        .profiler = nullptr,
    });
    REQUIRE_FALSE(sealed.has_value());
    CHECK(std::holds_alternative<isoline::api::EngineUnavailable>(sealed.error()));
    CHECK_FALSE(code->code.empty());
}

TEST_CASE("Precompiled.sealedCodeReleasesItsBytes")
{
    // A load of precompiled code holds the code's bytes only until they are sealed: the sealed copy is the
    // one that runs, so a second one would stay alive for the module's whole life.
    requireCompiledHost();
    auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Granted);
    auto const config = compiledConfig(memory);
    auto const module = isoline::execution::testing::moduleOf(AddModule);
    auto const code = std::make_shared<isoline::compiler::CompiledCode>(isoline::object::testing::compiled(
        *module,
        isoline::object::testing::configOf(*isoline::HostArchitecture,
                                           isoline::HostOperatingSystemAbi,
                                           isoline::compiler::BoundsMode::Explicit)));
    REQUIRE_FALSE(code->code.empty());
    auto const codeBytes = code->codeBytes;
    auto const sealed = isoline::api::engines::sealedCodeOf(isoline::api::engines::SealedCodeInput {
        .module = *module,
        .config = config,
        .code = code,
        .memory = *memory,
        .sealed = nullptr,
        .profiler = nullptr,
    });
    REQUIRE(sealed.has_value());
    CHECK(memory->seals() == 1);
    CHECK(code->code.empty());
    CHECK(code->code.capacity() == 0);
    CHECK(code->codeBytes == codeBytes);
}

TEST_CASE("Precompiled.describeNamesTheMissingCpuFeatures")
{
    auto const missing = CpuFeatures {}.with(CpuFeature::Lzcnt).with(CpuFeature::Popcnt);
    auto const text = isoline::api::describe(LoadError {
        PrecompiledRefused { .reason = PrecompiledRefusal::MissingCpuFeatures, .missing = missing } });
    CHECK(text.contains("POPCNT, LZCNT"));
    CHECK_FALSE(text.contains("BMI"));
}

TEST_CASE("Precompiled.describeNamesTheMissingAvx512Features")
{
    auto const missing = CpuFeatures {}.with(CpuFeature::Avx512F).with(CpuFeature::Avx512Bw);
    auto const text = isoline::api::describe(LoadError {
        PrecompiledRefused { .reason = PrecompiledRefusal::MissingCpuFeatures, .missing = missing } });
    CHECK(text.contains("AVX512F, AVX512BW"));
}

TEST_CASE("Artifact.avx512CodeRefusedOnAnAvx2Host")
{
    // D25: code compiled for the AVX-512 tier, once a selection row reads its features (Task 23b), names them
    // in its identity; a host whose probe reports the AVX2 tier (a fake one here) refuses it, naming what it
    // lacks, and a host of the AVX-512 tier runs it.
    using isoline::compiler::machine::Architecture;
    using isoline::compiler::machine::OperatingSystemAbi;
    using isoline::compiler::machine::TargetDescription;
    auto const tierNamed = [](std::string_view name) {
        return std::ranges::find(isoline::compiler::x86_64::SimdTierTable,
                                 name,
                                 &isoline::compiler::x86_64::SimdTierRow::name)
            ->features;
    };
    auto const avx2 = tierNamed("AVX2");
    auto const avx512 = tierNamed("AVX-512");
    auto identity = isoline::api::identityOf(isoline::api::IdentityInputs {
        .engine = ExecutionEngine::Compiled,
        .features = isoline::api::compiledFeatures(),
        .target = TargetDescription { .architecture = Architecture::X64, .abi = OperatingSystemAbi::SystemV },
        .guardLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 32U,
                                                        .guardBytes = uint64_t { 32 } << 20U },
    });
    identity.target.features = avx512;
    auto const hostOf = [](CpuFeatures probed) {
        return isoline::api::HostFacts {
            .host = TargetDescription { .architecture = Architecture::X64,
                                        .abi = OperatingSystemAbi::SystemV,
                                        .features = probed },
            .pageSize = uint64_t { 16 } << 10U,
            .compiledFeatures = isoline::api::compiledFeatures(),
        };
    };
    auto const refused = isoline::api::checkIdentityRunnableHere(identity, hostOf(avx2));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error()
          == PrecompiledRefused { .reason = PrecompiledRefusal::MissingCpuFeatures,
                                  .missing = avx512.without(avx2) });
    CHECK(isoline::api::describe(LoadError { refused.error() }).contains("AVX512F, AVX512BW, AVX512VL"));
    CHECK(isoline::api::describe(LoadError { refused.error() }).contains("AVX512DQ"));
    CHECK(isoline::api::checkIdentityRunnableHere(identity, hostOf(avx512)).has_value());
}

TEST_CASE("RunnableHere.rows")
{
    using isoline::compiler::machine::Architecture;
    using isoline::compiler::machine::OperatingSystemAbi;
    using isoline::compiler::machine::TargetDescription;
    auto const lzcnt = CpuFeatures {}.with(CpuFeature::Lzcnt);
    auto const good = isoline::api::identityOf(isoline::api::IdentityInputs {
        .engine = ExecutionEngine::Compiled,
        .features = isoline::api::compiledFeatures(),
        .target = TargetDescription { .architecture = Architecture::X64,
                                      .abi = OperatingSystemAbi::SystemV,
                                      .features = lzcnt },
        .guardLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 32,
                                                        .guardBytes = uint64_t { 32 } << 20 },
    });
    auto const host = isoline::api::HostFacts {
        .host = TargetDescription { .architecture = Architecture::X64,
                                    .abi = OperatingSystemAbi::SystemV,
                                    .features = lzcnt.with(CpuFeature::Popcnt) },
        .pageSize = uint64_t { 16 } << 10,
        .compiledFeatures = isoline::api::compiledFeatures(),
    };
    struct Row
    {
        std::string_view name;
        EngineIdentity identity;
        isoline::api::HostFacts host;
        std::optional<PrecompiledRefused> expected;
    };
    auto const row = GENERATE_COPY(
        Row { "a good identity", good, host, std::nullopt },
        Row { "an interpreter's identity",
              changed(good, [](EngineIdentity& identity) { identity.engine = ExecutionEngine::Interpreter; }),
              host,
              PrecompiledRefused { .reason = PrecompiledRefusal::NotCompiledEngine } },
        Row { "another architecture",
              changed(good,
                      [](EngineIdentity& identity) { identity.target.architecture = Architecture::Arm64; }),
              host,
              PrecompiledRefused { .reason = PrecompiledRefusal::WrongTarget } },
        Row { "another ABI",
              changed(good,
                      [](EngineIdentity& identity) { identity.target.abi = OperatingSystemAbi::Windows; }),
              host,
              PrecompiledRefused { .reason = PrecompiledRefusal::WrongTarget } },
        Row { "features not closed over their prerequisites",
              changed(good,
                      [](EngineIdentity& identity) {
                          identity.features =
                              isoline::api::FeatureSet::none().with(isoline::Feature::ReferenceTypes);
                      }),
              host,
              PrecompiledRefused { .reason = PrecompiledRefusal::UnsupportedFeatures } },
        Row { "features the host does not compile",
              good,
              changed(host,
                      [](isoline::api::HostFacts& facts) {
                          facts.compiledFeatures = isoline::api::FeatureSet::none();
                      }),
              PrecompiledRefused { .reason = PrecompiledRefusal::UnsupportedFeatures } },
        Row { "a guard of 32 MiB and 4 KiB on 16 KiB pages",
              changed(good,
                      [](EngineIdentity& identity) {
                          identity.guardLayout->guardBytes = (uint64_t { 32 } << 20) + (uint64_t { 4 } << 10);
                      }),
              host,
              PrecompiledRefused { .reason = PrecompiledRefusal::UnalignedGuard } },
        Row { "a guard past the maximum",
              changed(good,
                      [](EngineIdentity& identity) {
                          identity.guardLayout->guardBytes = isoline::runtime::MaximumGuardBytes * 2;
                      }),
              host,
              PrecompiledRefused { .reason = PrecompiledRefusal::UnalignedGuard } },
        Row { "a reservation whose guard overflows a u64",
              changed(good,
                      [](EngineIdentity& identity) {
                          identity.guardLayout->reservationBytes =
                              std::numeric_limits<uint64_t>::max() - (uint64_t { 4 } << 10);
                      }),
              host,
              PrecompiledRefused { .reason = PrecompiledRefusal::UnalignedGuard } },
        Row { "a zero guard",
              changed(good, [](EngineIdentity& identity) { identity.guardLayout->guardBytes = 0; }),
              host,
              PrecompiledRefused { .reason = PrecompiledRefusal::UnalignedGuard } },
        Row { "a reservation that is not whole pages",
              changed(good,
                      [](EngineIdentity& identity) {
                          identity.guardLayout->reservationBytes += uint64_t { 4 } << 10;
                      }),
              host,
              PrecompiledRefused { .reason = PrecompiledRefusal::UnalignedGuard } },
        Row { "a page size of zero",
              good,
              isoline::api::HostFacts {
                  .host = host.host, .pageSize = 0, .compiledFeatures = host.compiledFeatures },
              PrecompiledRefused { .reason = PrecompiledRefusal::UnalignedGuard } },
        Row { "explicit bounds checks (no layout) on a page size of zero",
              changed(good, [](EngineIdentity& identity) { identity.guardLayout.reset(); }),
              isoline::api::HostFacts {
                  .host = host.host, .pageSize = 0, .compiledFeatures = host.compiledFeatures },
              std::nullopt },
        Row { "a CPU without Lzcnt",
              good,
              isoline::api::HostFacts {
                  .host = TargetDescription { .architecture = Architecture::X64,
                                              .abi = OperatingSystemAbi::SystemV,
                                              .features = CpuFeatures {}.with(CpuFeature::Popcnt) },
                  .pageSize = host.pageSize,
                  .compiledFeatures = host.compiledFeatures },
              PrecompiledRefused { .reason = PrecompiledRefusal::MissingCpuFeatures, .missing = lzcnt } },
        // Code compiled for two features a lowering reads on a CPU with one of them: refused, naming the one
        // missing, whatever else the host has. (An identity names only features a lowering reads,
        // isoline#108: AVX-512 never reaches it, so a host without AVX-512 is never refused for it.)
        Row { "BMI1 and BMI2 code on a CPU with BMI1 only",
              changed(good,
                      [](EngineIdentity& identity) {
                          identity.target.features =
                              identity.target.features.with(CpuFeature::Bmi1).with(CpuFeature::Bmi2);
                      }),
              isoline::api::HostFacts {
                  .host =
                      TargetDescription {
                          .architecture = Architecture::X64,
                          .abi = OperatingSystemAbi::SystemV,
                          .features = host.host.features.with(CpuFeature::Bmi1).with(CpuFeature::Avx512F) },
                  .pageSize = host.pageSize,
                  .compiledFeatures = host.compiledFeatures },
              PrecompiledRefused { .reason = PrecompiledRefusal::MissingCpuFeatures,
                                   .missing = CpuFeatures {}.with(CpuFeature::Bmi2) } });
    CAPTURE(row.name);
    auto const checked = isoline::api::checkIdentityRunnableHere(row.identity, row.host);
    if (!row.expected)
    {
        CHECK(checked.has_value());
        return;
    }
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error() == *row.expected);
}

// A proof is unforgeable: only an Engine constructs one (its Key), nothing default-constructs one, and it is
// no aggregate a caller could brace-initialize; and it is copy-only, so a moved-from proof never exists.
static_assert(!std::is_default_constructible_v<isoline::api::ValidationProof>);
static_assert(!std::is_aggregate_v<isoline::api::ValidationProof>);
static_assert(!std::is_default_constructible_v<isoline::api::ValidationProof::Key>);
static_assert(std::is_copy_constructible_v<isoline::api::ValidationProof>);

TEST_CASE("Precompiled.anotherContextSlotListIsRefused")
{
    requireCompiledHost();
    // Code compiled for one list of context slot imports never loads where another was asked for, by any
    // overload and from either kind of source, and nothing of it is sealed.
    using List = std::vector<isoline::runtime::ContextSlotImport>;
    auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Granted);
    auto const engine = Engine { compiledConfig(memory) };
    auto const module = wasmOf(isoline::runtime::testing::ContextSlotModule);
    auto const both = List { isoline::runtime::testing::ContextSlotModuleList.begin(),
                             isoline::runtime::testing::ContextSlotModuleList.end() };
    auto otherSlot = both;
    otherSlot[0].access.slot = 1;
    auto const lists = std::vector<List> { {}, both, { both[0] }, { both[1] }, otherSlot };
    for (auto const& compiledFor: lists)
    {
        auto const precompiled = engine.precompileWithProof(module, compiledFor);
        REQUIRE(precompiled.has_value());
        auto const sealed = sealCore(engine.identity(), module, precompiled->payload, compiledFor);
        auto const embedded = sealEmbedded(engine.identity(), precompiled->payload);
        auto const channel = isoline::cache::acceptFromTrustedChannel(
            std::vector<std::byte> { sealed.bytes().begin(), sealed.bytes().end() }, {});
        REQUIRE(channel.has_value());
        for (auto const& askedFor: lists)
        {
            auto const caller = CallerModuleBytes {};
            auto const sealsBefore = memory->seals();
            auto const loads = std::vector {
                engine.loadPrecompiled(reverified(sealed), caller, askedFor),
                engine.loadPrecompiled(sealed, precompiled->proof, caller, askedFor),
                engine.loadPrecompiled(*channel, caller, askedFor),
                engine.loadPrecompiled(embedded, CallerModuleBytes { module }, askedFor),
            };
            for (auto const& loaded: loads)
            {
                if (askedFor != compiledFor)
                {
                    CHECK(refusalOf(loaded).reason == PrecompiledRefusal::ContextSlotsMismatch);
                    continue;
                }
                REQUIRE(loaded.has_value());
                CHECK(std::ranges::equal(loaded->contextSlots(), askedFor));
                CHECK(std::ranges::equal(loaded->code()->contextSlots(), askedFor));
            }
            CHECK(memory->seals() == sealsBefore + (askedFor == compiledFor ? loads.size() : 0));
        }
        // Without the argument the empty list is asked for.
        CHECK(engine.loadPrecompiled(sealed, CallerModuleBytes {}).has_value() == compiledFor.empty());
    }
}

TEST_CASE("Precompiled.hostileContextSlotsAreRefused")
{
    requireCompiledHost();
    // A payload whose list is malformed is refused although the very same list is asked for.
    auto const engine = Engine { compiledConfig() };
    auto const module = wasmOf(isoline::runtime::testing::ContextSlotModule);
    auto const& both = isoline::runtime::testing::ContextSlotModuleList;
    auto const payload = engine.precompileWithProof(module, both);
    REQUIRE(payload.has_value());
    auto slotPastTheLast = both[0];
    slotPastTheLast.access.slot = 2;
    auto ownFunction = both[0];
    ownFunction.function = 2;
    auto pastEveryFunction = both[0];
    pastEveryFunction.function = 0xFFFF'FFFF;

    struct Row
    {
        std::vector<isoline::runtime::ContextSlotImport> list;
        isoline::object::PayloadError error;
    };
    auto const rows = std::vector<Row> {
        { .list = { both[1], both[0] }, .error = isoline::object::PayloadError::NotAscending },
        { .list = { both[0], both[0] }, .error = isoline::object::PayloadError::NotAscending },
        { .list = { slotPastTheLast }, .error = isoline::object::PayloadError::ValueMismatch },
        { .list = { ownFunction }, .error = isoline::object::PayloadError::ValueMismatch },
        { .list = { pastEveryFunction }, .error = isoline::object::PayloadError::ValueMismatch },
    };
    for (auto const& row: rows)
    {
        auto hostile = decoded(payload->payload, engine.identity());
        hostile.code.contextSlots = row.list;
        auto const sealed =
            sealEmbedded(engine.identity(), isoline::object::encodePayload(hostile.code, hostile.moduleHash));
        auto const refused =
            refusalOf(engine.loadPrecompiled(sealed, CallerModuleBytes { module }, row.list));
        CHECK(refused.reason == PrecompiledRefusal::StructureInvalid);
        CHECK(refused.payload == row.error);
        CHECK(refusalOf(engine.loadPrecompiled(sealed, CallerModuleBytes { module }, both)).reason
              == PrecompiledRefusal::ContextSlotsMismatch);
    }
}
