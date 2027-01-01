// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <memory_resource>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/HostTarget.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/testing/CompiledEngineDoubles.hpp>
#include <isoline/api/testing/Contract.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/binary/testing/OpcodeRowModules.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/object/PayloadError.hpp>
#include <isoline/object/testing/CompiledSamples.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/testing/ContextSlotSample.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidationError.hpp>

using isoline::api::CompileLimitExceeded;
using isoline::api::Dispatch;
using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::EngineIdentity;
using isoline::api::ExecutionEngine;
using isoline::api::ExecutionMode;
using isoline::api::Feature;
using isoline::api::FeatureSet;
using isoline::api::LoadError;
using isoline::api::ModuleTooLarge;
using isoline::api::ThreadPreparation;
using isoline::api::testing::CountingCodeMemory;
using isoline::api::testing::FakeCpu;
using isoline::binary::DecodeError;
using isoline::binary::DecodeErrorCode;
using isoline::binary::FuncType;
using isoline::binary::testing::ModuleBuilder;
using isoline::validate::ValidationError;
using isoline::validate::ValidationErrorCode;

namespace
{

/// A module with nothing in it: the magic number and the version, 8 bytes.
std::vector<std::byte> emptyModuleBytes()
{
    return ModuleBuilder {}.build();
}

/// The empty module followed by one byte, which is not a section: 9 bytes that do not decode.
std::vector<std::byte> nineBytes()
{
    auto bytes = emptyModuleBytes();
    bytes.push_back(std::byte { 0x00 });
    return bytes;
}

/// A module whose magic is wrong.
std::vector<std::byte> badMagicBytes()
{
    auto bytes = emptyModuleBytes();
    bytes.front() = std::byte { 0x01 };
    return bytes;
}

/// A module of one function [] -> [i32] whose body adds on an empty stack.
std::vector<std::byte> addOnEmptyStackBytes()
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = {}, .results = { isoline::binary::I32 } }).function(0, {}, { 0x6A });
    return builder.build();
}

/// A module of one function [] -> [] whose body pushes a v128 constant and drops it.
std::vector<std::byte> v128ConstBytes()
{
    auto body = std::vector<uint8_t> { 0xFD, 0x0C }; // v128.const
    body.resize(body.size() + 16, 0x00);
    body.push_back(0x1A); // drop
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, {}, std::move(body));
    return builder.build();
}

/// A module of one function [] -> [] whose body pushes an i32 constant and drops it @p count times: twice
/// as many instructions.
std::vector<std::byte> pushAndDropBytes(uint32_t count)
{
    auto body = std::vector<uint8_t> {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
    {
        body.push_back(0x41); // i32.const 0
        body.push_back(0x00);
        body.push_back(0x1A); // drop
    }
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, {}, std::move(body));
    return builder.build();
}

/// A module of one function [] -> [] whose body pushes @p count i32 constants and drops them all.
std::vector<std::byte> tallStackBytes(uint32_t count)
{
    auto body = std::vector<uint8_t> {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
    {
        // Pushed one by one: GCC 14's release build reports inserting a list as a stringop-overflow.
        body.push_back(0x41); // i32.const 0
        body.push_back(0x00);
    }
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
        body.push_back(0x1A); // drop
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, {}, std::move(body));
    return builder.build();
}

} // namespace

TEST_CASE("Engine.refusesAModuleAboveTheSizeLimit")
{
    auto const engine = Engine { EngineConfig { .load = { .maxModuleBytes = 8 } } };
    CHECK(engine.load(emptyModuleBytes()).has_value()); // the empty module is 8 bytes

    auto const refused = engine.load(nineBytes());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error()
          == LoadError { ModuleTooLarge { .bytes = 9, .limit = 8 } }); // refused before decoding

    // The same bytes under a limit they fit are decoded, and fail there.
    auto const decoded = Engine { EngineConfig { .load = { .maxModuleBytes = 9 } } }.load(nineBytes());
    REQUIRE_FALSE(decoded.has_value());
    CHECK(std::holds_alternative<DecodeError>(decoded.error()));
}

TEST_CASE("Engine.decodeAndValidationErrorsAreDistinct")
{
    auto const engine = Engine { EngineConfig {} };

    auto const malformed = engine.load(badMagicBytes());
    REQUIRE_FALSE(malformed.has_value());
    CHECK(malformed.error() == LoadError { DecodeError { DecodeErrorCode::MagicHeaderNotDetected, 0 } });

    auto const invalid = engine.load(addOnEmptyStackBytes());
    REQUIRE_FALSE(invalid.has_value());
    REQUIRE(std::holds_alternative<ValidationError>(invalid.error()));
    CHECK(std::get<ValidationError>(invalid.error()).code == ValidationErrorCode::TypeMismatch);
}

TEST_CASE("Engine.tellsAnImplementationLimitFromAnInvalidModule")
{
    using isoline::api::isImplementationLimit;
    auto const tooLarge = Engine { EngineConfig { .load = { .maxModuleBytes = 8 } } }.load(nineBytes());
    REQUIRE_FALSE(tooLarge.has_value());
    CHECK(isImplementationLimit(tooLarge.error()));

    auto const malformed = Engine { EngineConfig {} }.load(badMagicBytes());
    REQUIRE_FALSE(malformed.has_value());
    CHECK_FALSE(isImplementationLimit(malformed.error()));

    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).importFunction("m", "f", 0);
    auto const pastImports =
        Engine { EngineConfig { .load = { .decode = { .maxImports = 0 } } } }.load(builder.build());
    REQUIRE_FALSE(pastImports.has_value());
    REQUIRE(std::holds_alternative<DecodeError>(pastImports.error()));
    CHECK(isImplementationLimit(pastImports.error()));

    auto const invalid = Engine { EngineConfig {} }.load(addOnEmptyStackBytes());
    REQUIRE_FALSE(invalid.has_value());
    CHECK_FALSE(isImplementationLimit(invalid.error()));

    // Three operands at once, past a cap of max(maxParams, maxResults) = 1 with no allowance per
    // instruction: valid, but refused by the validator's own limit.
    auto const tall = Engine {
        EngineConfig {
            .load = { .decode = { .maxParams = 1, .maxResults = 1, .maxOperandsPerInstruction = 0 } } }
    }.load(tallStackBytes(3));
    REQUIRE_FALSE(tall.has_value());
    REQUIRE(std::holds_alternative<ValidationError>(tall.error()));
    CHECK(isImplementationLimit(tall.error()));
    CHECK(Engine { EngineConfig {} }.load(tallStackBytes(3)).has_value());
}

TEST_CASE("Engine.honoursItsFeatures")
{
    CHECK(Engine { EngineConfig {} }.load(v128ConstBytes()).has_value());

    auto const withoutSimd =
        Engine { EngineConfig { .features = FeatureSet::wasm2().without(Feature::Simd) } };
    auto const refused = withoutSimd.load(v128ConstBytes());
    REQUIRE_FALSE(refused.has_value());
    REQUIRE(std::holds_alternative<DecodeError>(refused.error()));
    CHECK(std::get<DecodeError>(refused.error()).code == DecodeErrorCode::IllegalOpcode);
    CHECK(isoline::api::requiredFeature(refused.error()) == Feature::Simd);
    CHECK_FALSE(isoline::api::isImplementationLimit(refused.error()));

    // The engine passes its decode limits on, too.
    auto const narrow = Engine { EngineConfig { .load = { .decode = { .maxFunctionBodySize = 4 } } } };
    CHECK_FALSE(narrow.load(v128ConstBytes()).has_value());
}

TEST_CASE("Engine.requiresAClosedFeatureSet")
{
    // Relaxed SIMD without SIMD is not closed; withPrerequisites() is how an embedder closes it.
    auto const open = FeatureSet::wasm2().without(Feature::Simd).with(Feature::RelaxedSimd);
    REQUIRE_FALSE(open.checkPrerequisites().has_value());

    auto const engine = Engine { EngineConfig { .features = open.withPrerequisites() } };
    CHECK(engine.config().features.checkPrerequisites().has_value());
    CHECK(engine.load(v128ConstBytes()).has_value());
}

TEST_CASE("Engine.interpreterIsTheDefault")
{
    CHECK(EngineConfig {}.engine == ExecutionEngine::Interpreter);
    CHECK(EngineConfig {}.dispatch == isoline::api::bestDispatch());
}

TEST_CASE("Engine.refusesOverTheCompileBudget")
{
    // 1'000 instructions lower into more than 128 bytes: the interpreter refuses the module at its one
    // function, an implementation limit; the reference engine lowers nothing, and loads it.
    auto const bytes = pushAndDropBytes(500);
    auto const interpreted = Engine { EngineConfig { .load = { .maxCompileBytes = 128 } } }.load(bytes);
    REQUIRE_FALSE(interpreted.has_value());
    REQUIRE(std::holds_alternative<CompileLimitExceeded>(interpreted.error()));
    auto const refused = std::get<CompileLimitExceeded>(interpreted.error());
    CHECK(refused.codeIndex == 0);
    CHECK(refused.limit == 128);
    CHECK(refused.kind == isoline::api::CompileLimit::Budget);
    CHECK(refused.requested > 0);
    CHECK(interpreted.error()
          == LoadError {
              CompileLimitExceeded { .codeIndex = 0, .requested = refused.requested, .limit = 128 } });
    CHECK(refused != CompileLimitExceeded { .codeIndex = 1, .requested = refused.requested, .limit = 128 });
    CHECK(isoline::api::isImplementationLimit(interpreted.error()));
    CHECK_FALSE(isoline::api::requiredFeature(interpreted.error()).has_value());
    auto const reference = Engine {
        EngineConfig { .engine = ExecutionEngine::Reference, .load = { .maxCompileBytes = 128 } }
    }.load(bytes);
    REQUIRE(reference.has_value());
    CHECK(reference->code() == nullptr);
    // The default budget lowers it.
    auto const lowered = Engine { EngineConfig {} }.load(bytes);
    REQUIRE(lowered.has_value());
    CHECK(lowered->code() != nullptr);
}

namespace
{

/// Refuses every allocation, as a host out of memory does.
class ExhaustedMemory final: public std::pmr::memory_resource
{
    void* do_allocate(std::size_t /*bytes*/, std::size_t /*alignment*/) override { throw std::bad_alloc {}; }
    void do_deallocate(void* /*pointer*/, std::size_t /*bytes*/, std::size_t /*alignment*/) override {}
    [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }
};

/// Passes every allocation on to the global heap, and counts those not yet returned in a counter it does not
/// own, which outlives it: nothing but its owners keeps its storage, so destroying it frees it.
class LiveMemory final: public std::pmr::memory_resource
{
  public:
    /// A resource that counts into @p live.
    /// @param live The counter; must outlive the resource.
    explicit LiveMemory(int64_t& live) noexcept: _live { &live } {}

  private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override
    {
        ++*_live;
        return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }
    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override
    {
        --*_live;
        std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
    }
    [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }

    int64_t* _live;
};

} // namespace

TEST_CASE("Engine.lowersIntoItsLoweringMemory")
{
    // The interpreter lowers into the memory its configuration names: one with nothing to give refuses the
    // module as the host out of memory, which no limit lifts. The reference engine lowers nothing.
    auto const bytes = pushAndDropBytes(1);
    auto const exhausted = std::make_shared<ExhaustedMemory>();
    auto const interpreted = Engine { EngineConfig { .loweringMemory = exhausted } }.load(bytes);
    REQUIRE_FALSE(interpreted.has_value());
    CHECK(interpreted.error() == LoadError { isoline::api::HostMemoryExhausted {} });
    CHECK_FALSE(isoline::api::isImplementationLimit(interpreted.error()));
    CHECK(Engine { EngineConfig { .engine = ExecutionEngine::Reference, .loweringMemory = exhausted } }
              .load(bytes)
              .has_value());
}

TEST_CASE("Engine.loweringMemoryLivesAsLongAsItsCode")
{
    // A store's instance keeps the code it runs, and the code the memory it was lowered into: the engine, the
    // module and the caller's handle on the memory go first, and destroying the store last returns every
    // allocation to the memory before it is freed. Nothing else keeps the memory's storage, so a record
    // returned to it after it is gone is a use after free that AddressSanitizer reports.
    auto live = int64_t { 0 };
    auto memory = std::make_shared<LiveMemory>(live);
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = std::optional<isoline::api::Store> {};
    {
        auto const engine = Engine { EngineConfig { .loweringMemory = memory } };
        auto const module = engine.load(pushAndDropBytes(4));
        REQUIRE(module.has_value());
        store.emplace(engine, allocator);
        REQUIRE(store->instantiate(*module, isoline::api::Imports {}).has_value());
    }
    memory.reset();
    CHECK(live > 0);
    store.reset();
    CHECK(live == 0);
}

TEST_CASE("Engine.lowersOnceForManyStores")
{
    // One module, instantiated by 8 stores on 8 threads: every instance runs the one lowered module the
    // engine made when it loaded it.
    namespace contract = isoline::api::testing::contract;
    constexpr auto Threads = 8U;
    auto const engine = Engine { EngineConfig {} };
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = {}, .results = { isoline::binary::I32 } })
        .function(0, {}, { 0x41, 0x2A }) // i32.const 42
        .exportFunction("answer", 0);
    auto const module = engine.load(builder.build());
    REQUIRE(module.has_value());
    REQUIRE(module->code() != nullptr);
    /// What one thread saw: whether its instance runs the module's code, and what it answered.
    struct Seen
    {
        bool sharesTheCode = false;
        int32_t answer = 0;
    };
    auto const instantiate = [&] {
        auto const preparation = engine.prepareThread();
        auto allocator = isoline::api::HeapMemoryAllocator {};
        auto store = isoline::api::Store { engine, allocator };
        auto const instance = store.instantiate(*module, isoline::api::Imports {});
        if (!preparation || !instance)
            return Seen {};
        auto& runtime = isoline::api::testing::runtimeOf(store);
        auto const& code =
            runtime.moduleInstance(isoline::api::testing::RuntimeAccess::addressOf(*instance)).code;
        auto results = std::array<isoline::api::Value, 1> {};
        auto const answer = instance->function("answer");
        if (!answer || !instance->call(*answer, {}, results))
            return Seen {};
        return Seen { .sharesTheCode = code.get() == module->code().get(),
                      .answer = static_cast<int32_t>(std::get<isoline::api::I32>(results[0]).bits) };
    };
    auto workers = std::vector<std::unique_ptr<contract::Worker<Seen>>> {};
    for ([[maybe_unused]] auto const thread: std::views::iota(0U, Threads))
        workers.push_back(std::make_unique<contract::Worker<Seen>>(instantiate));
    for (auto const& worker: workers)
    {
        auto const seen = worker->result("an instantiating thread");
        CHECK(seen.sharesTheCode);
        CHECK(seen.answer == 42);
    }
}

TEST_CASE("Engine.keepsItsConfiguration")
{
    auto const config = EngineConfig { .features = FeatureSet::wasm2(),
                                       .mode = ExecutionMode::Deterministic,
                                       .load = { .maxModuleBytes = 1024, .decode = { .maxImports = 7 } },
                                       .store = { .maxMemoryBytes = 4096 } };
    auto const engine = Engine { config };
    CHECK(engine.config().identity() == config.identity());
    CHECK(engine.config().load == config.load);
    CHECK(engine.config().load.decode.maxImports == 7);
    CHECK(engine.config().store.maxMemoryBytes == 4096);
}

TEST_CASE("Engine.identityIsWhatCodeDependsOn")
{
    auto const wasm3 = EngineConfig {};
    CHECK(wasm3.identity()
          == EngineIdentity { .engine = isoline::api::ExecutionEngine::Interpreter,
                              .mode = ExecutionMode::Production,
                              .features = FeatureSet::wasm3(),
                              .dispatch = isoline::api::bestDispatch() });
    CHECK(EngineConfig { .engine = ExecutionEngine::Reference }.identity()
          == EngineIdentity { .engine = isoline::api::ExecutionEngine::Reference,
                              .mode = ExecutionMode::Production,
                              .features = FeatureSet::wasm3(),
                              .dispatch = std::nullopt });
    CHECK(EngineConfig { .features = FeatureSet::wasm2() }.identity() != wasm3.identity());
    CHECK(EngineConfig { .mode = ExecutionMode::Deterministic }.identity() != wasm3.identity());
    // Limits decide whether a module loads, not what its code is.
    CHECK(EngineConfig { .load = { .maxModuleBytes = 1, .decode = { .maxImports = 1 } } }.identity()
          == wasm3.identity());
    CHECK(EngineConfig { .store = { .maxMemoryBytes = 1 } }.identity() == wasm3.identity());
    CHECK(EngineConfig { .load = { .maxCompileBytes = 1 } }.identity() == wasm3.identity());
}

TEST_CASE("Engine.prepareThreadAndGuard")
{
    static_assert(std::is_move_constructible_v<ThreadPreparation>);
    static_assert(!std::is_copy_constructible_v<ThreadPreparation>);
    static_assert(!std::is_copy_assignable_v<ThreadPreparation>);

    auto const engine = Engine { EngineConfig {} };
    auto preparation = engine.prepareThread();
    REQUIRE(preparation.has_value());
    CHECK(preparation->empty()); // an interpreter needs nothing of a thread
    CHECK(engine.requiredGuardBytes() == 0);
}

TEST_CASE("Engine.threadPreparationReleasesWhatItHolds")
{
    /// A thread resource that reports its release.
    class Resource final: public isoline::api::IThreadResource
    {
      public:
        explicit Resource(int& releases) noexcept: _releases { &releases } {}
        ~Resource() override { ++*_releases; }
        Resource(Resource const&) = delete;
        Resource& operator=(Resource const&) = delete;
        Resource(Resource&&) = delete;
        Resource& operator=(Resource&&) = delete;

      private:
        int* _releases;
    };

    auto releases = 0;
    {
        auto token = ThreadPreparation { std::make_unique<Resource>(releases) };
        CHECK_FALSE(token.empty());
        auto const moved = std::move(token);
        CHECK_FALSE(moved.empty());
        CHECK(releases == 0);
    }
    CHECK(releases == 1);
}

TEST_CASE("Engine.hostMemoryExhaustionIsNeitherALimitNorAFeature")
{
    using isoline::api::HostMemoryExhausted;
    auto const exhausted = LoadError { HostMemoryExhausted {} };
    CHECK(exhausted == LoadError { HostMemoryExhausted {} });
    CHECK_FALSE(isoline::api::isImplementationLimit(exhausted));
    CHECK_FALSE(isoline::api::requiredFeature(exhausted).has_value());
    CHECK_FALSE(
        isoline::api::requiredFeature(LoadError { ModuleTooLarge { .bytes = 9, .limit = 8 } }).has_value());
}

TEST_CASE("Contract.Engine.interpreterDispatchMustBeAvailable", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    // One past the last Dispatch: no build compiles it, whether or not a probe row passed for TailCall.
    auto const uncompiled = static_cast<Dispatch>(std::to_underlying(Dispatch::TailCall) + 1);
    std::ignore = Engine { EngineConfig { .engine = ExecutionEngine::Interpreter, .dispatch = uncompiled } };
    FAIL("SURVIVED: the interpreter accepted a dispatch this build did not compile");
}

TEST_CASE("Contract.Engine.knownEngine", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    // One past the last ExecutionEngine: no row names it.
    auto const unknown = static_cast<ExecutionEngine>(std::to_underlying(ExecutionEngine::Compiled) + 1);
    std::ignore = Engine { EngineConfig { .engine = unknown } };
    FAIL("SURVIVED: an engine of no ExecutionEngine enumerator");
}

TEST_CASE("Contract.Engine.waitInterruptSliceIsPositive", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    // A slice of zero: every store's own wait environment would park in slices of it.
    auto config = EngineConfig {};
    config.waitInterruptSlice = std::chrono::nanoseconds { 0 };
    std::ignore = Engine { config };
    FAIL("SURVIVED: an engine of a wait slice of zero");
}

TEST_CASE("Contract.Engine.executionEngineNameOfAnEngine", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    // One past the last ExecutionEngine: it has no name.
    auto const unknown = static_cast<ExecutionEngine>(std::to_underlying(ExecutionEngine::Compiled) + 1);
    std::ignore = isoline::api::executionEngineName(unknown);
    FAIL("SURVIVED: a name for an engine of no ExecutionEngine enumerator");
}

TEST_CASE("Engine.rowsNameEveryEngine")
{
    namespace engines = isoline::api::engines;
    // One past the last ExecutionEngine: no row names it, and no identity carries a dispatch for it.
    auto const unknown = static_cast<ExecutionEngine>(std::to_underlying(ExecutionEngine::Compiled) + 1);
    for (auto const engine:
         { ExecutionEngine::Reference, ExecutionEngine::Interpreter, ExecutionEngine::Compiled })
    {
        REQUIRE(engines::rowOf(engine) != nullptr);
        CHECK(engines::rowOf(engine)->engine == engine);
        CHECK(engines::rowNamed(engines::rowOf(engine)->name) == engines::rowOf(engine));
    }
    CHECK(engines::rowOf(unknown) == nullptr);
    CHECK(engines::rowNamed("jit") == nullptr);
    CHECK_FALSE(EngineConfig { .engine = unknown }.identity().dispatch.has_value());
}

TEST_CASE("Engine.referenceIgnoresTheDispatch")
{
    // The reference engine lowers nothing: a dispatch no build compiles is no part of it.
    auto const uncompiled = static_cast<Dispatch>(std::to_underlying(Dispatch::TailCall) + 1);
    auto const engine =
        Engine { EngineConfig { .engine = ExecutionEngine::Reference, .dispatch = uncompiled } };
    CHECK_FALSE(engine.config().identity().dispatch.has_value());
    CHECK(engine.load(emptyModuleBytes()).has_value());
}

namespace
{

using isoline::execution::hostRunsCompiledCode;

/// A float row that pins the control register, as every host's but the portable one's.
constexpr auto Pinned = isoline::runtime::FloatEnvironmentPinning::Pinned;

/// Why the compiled engine refuses every load on this host where it does not run compiled code
/// (hostRunsCompiledCode()): no backend for its architecture, or a float row that does not pin.
[[nodiscard]] isoline::api::EngineUnavailableReason hostUnavailability() noexcept
{
    return isoline::compiler::machine::offeredTargetRowOf(isoline::HostArchitecture) == nullptr
               ? isoline::api::EngineUnavailableReason::NoBackendForHost
               : isoline::api::EngineUnavailableReason::FloatEnvironmentUnpinned;
}

/// A compiled engine's configuration: the features it compiles and the running CPU's own.
[[nodiscard]] EngineConfig compiledConfig()
{
    return EngineConfig { .features = isoline::api::compiledFeatures(),
                          .engine = ExecutionEngine::Compiled,
                          .cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features() };
}

/// A module exporting add: [i32 i32] -> [i32].
std::vector<std::byte> addModuleBytes()
{
    auto builder = ModuleBuilder {};
    builder
        .type(FuncType { .params = { isoline::binary::I32, isoline::binary::I32 },
                         .results = { isoline::binary::I32 } })
        .function(0, {}, { 0x20, 0x00, 0x20, 0x01, 0x6A }) // local.get 0, local.get 1, i32.add
        .exportFunction("add", 0);
    return builder.build();
}

/// The unavailability @p loaded failed with (REQUIRE: it failed so).
[[nodiscard]] isoline::api::EngineUnavailableReason unavailableOf(
    std::expected<isoline::api::Module, LoadError> const& loaded)
{
    REQUIRE_FALSE(loaded.has_value());
    auto const* const unavailable = std::get_if<isoline::api::EngineUnavailable>(&loaded.error());
    REQUIRE(unavailable != nullptr);
    return unavailable->reason;
}

/// add(2, 3) on @p engine's compiled @p module (addModuleBytes()), instantiated in a store of its own.
[[nodiscard]] uint32_t addsTwoAndThree(Engine const& engine, isoline::api::Module const& module)
{
    REQUIRE(module.code() != nullptr);
    CHECK(module.code()->engine() == ExecutionEngine::Compiled);
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto const instance = store.instantiate(module, isoline::api::Imports {});
    REQUIRE(instance.has_value());
    auto const add = instance->function("add");
    REQUIRE(add.has_value());
    auto results = std::array<isoline::api::Value, 1> {};
    auto const arguments =
        std::array<isoline::api::Value, 2> { isoline::api::I32 { 2 }, isoline::api::I32 { 3 } };
    REQUIRE(instance->call(*add, arguments, results).has_value());
    return std::get<isoline::api::I32>(results[0]).bits;
}

} // namespace

TEST_CASE("Engine.bestExecutionEngineIsCompiledWhereCompiledCodeLoads")
{
    // The oracle is what the compiled engine does, not the predicate bestExecutionEngine() decides by: a
    // compiled engine of this CPU's features loads a module here, or is refused for want of a backend or of a
    // pinned float row (MSVC on arm64), which bestExecutionEngine() names too.
    auto const loaded = Engine { compiledConfig() }.load(addModuleBytes());
    auto const best = isoline::api::bestExecutionEngine();
    auto const* const unavailable =
        loaded ? nullptr : std::get_if<isoline::api::EngineUnavailable>(&loaded.error());
    if (unavailable != nullptr
        && (unavailable->reason == isoline::api::EngineUnavailableReason::NoBackendForHost
            || unavailable->reason == isoline::api::EngineUnavailableReason::FloatEnvironmentUnpinned))
    {
        CHECK(best.engine == ExecutionEngine::Interpreter);
        CHECK(best.compiledUnavailable == unavailable->reason);
    }
    else
    {
        // Loaded; or refused for what bestExecutionEngine() deliberately leaves to the load (code memory, the
        // host's convention), which still makes the compiled engine the best this host has.
        CHECK(best.engine == ExecutionEngine::Compiled);
        CHECK_FALSE(best.compiledUnavailable.has_value());
    }
    // A host with an offered backend and a pinning float row, by the rows themselves: there, the compiled
    // engine is the best.
    if (isoline::compiler::machine::offeredTargetRowOf(isoline::HostArchitecture) != nullptr
        && isoline::runtime::pinningOf(isoline::runtime::hostFloatControlLayout())
               == isoline::runtime::FloatEnvironmentPinning::Pinned)
        CHECK(best.engine == ExecutionEngine::Compiled);
}

TEST_CASE("Engine.bestExecutionEngineForAHost")
{
    // The decision, of a host given rather than probed: a host with a backend and a pinning float row gets
    // the compiled engine, one without a backend the interpreter and NoBackendForHost, one whose float row is
    // portable the interpreter and FloatEnvironmentUnpinned. Its CPU never lacks a feature the compiled
    // engine is configured with, as they are the CPU's own.
    using isoline::api::CpuFeature;
    using isoline::api::CpuFeatures;
    using isoline::api::ExecutionEngineChoice;
    using isoline::api::engines::bestExecutionEngineFor;
    using isoline::runtime::FloatEnvironmentPinning;
    auto const x64 = isoline::compiler::machine::Architecture::X64;
    auto const cpu = CpuFeatures {}.with(CpuFeature::Lzcnt).with(CpuFeature::Popcnt);
    CHECK(bestExecutionEngineFor(x64, FloatEnvironmentPinning::Pinned, cpu)
          == ExecutionEngineChoice { .engine = ExecutionEngine::Compiled,
                                     .compiledUnavailable = std::nullopt });
    CHECK(bestExecutionEngineFor(x64, FloatEnvironmentPinning::Pinned, CpuFeatures {})
          == ExecutionEngineChoice { .engine = ExecutionEngine::Compiled,
                                     .compiledUnavailable = std::nullopt });
    CHECK(bestExecutionEngineFor(std::nullopt, FloatEnvironmentPinning::Pinned, cpu)
          == ExecutionEngineChoice { .engine = ExecutionEngine::Interpreter,
                                     .compiledUnavailable =
                                         isoline::api::EngineUnavailableReason::NoBackendForHost });
    CHECK(bestExecutionEngineFor(x64, FloatEnvironmentPinning::Portable, cpu)
          == ExecutionEngineChoice { .engine = ExecutionEngine::Interpreter,
                                     .compiledUnavailable =
                                         isoline::api::EngineUnavailableReason::FloatEnvironmentUnpinned });
}

TEST_CASE("Engine.describeWordsEveryLoadError")
{
    using isoline::api::describe;
    auto const engine = Engine { EngineConfig {} };
    auto const malformed = engine.load(badMagicBytes());
    REQUIRE_FALSE(malformed.has_value());
    CHECK(describe(malformed.error()) == "malformed module: magic header not detected");
    auto const invalid = engine.load(addOnEmptyStackBytes());
    REQUIRE_FALSE(invalid.has_value());
    CHECK(describe(invalid.error()).starts_with("invalid module: type mismatch"));
    CHECK(describe(LoadError { ModuleTooLarge { .bytes = 9, .limit = 8 } })
          == "the module is 9 bytes, above the limit of 8 (LoadLimits::maxModuleBytes)");
    CHECK(describe(LoadError { isoline::api::HostMemoryExhausted {} })
          == "the host ran out of memory loading it");
    CHECK(describe(LoadError { CompileLimitExceeded {
              .requested = 10, .limit = 4, .kind = isoline::api::CompileLimit::FrameSlots } })
          == "the module exceeds the frame slots limit: it needs 10 slots, at most 4 are allowed");
    auto const refused = isoline::api::CompileRefused { .error = isoline::compiler::CompileError {} };
    CHECK(describe(LoadError { refused })
          == "the compiler refused it: " + isoline::compiler::describe(refused.error));
    CHECK(describe(LoadError { isoline::api::EngineUnavailable {
              .reason = isoline::api::EngineUnavailableReason::NoBackendForHost } })
          == "the engine cannot run here: no compiled backend generates code for this host");
    CHECK(describe(LoadError { isoline::api::PrecompiledRefused {
              .reason = isoline::api::PrecompiledRefusal::IdentityMismatch } })
          == "precompiled code refused: the object was compiled for an engine of another identity");
    CHECK(describe(LoadError { isoline::api::PrecompiledRefused {
              .reason = isoline::api::PrecompiledRefusal::StructureInvalid,
              .payload = isoline::object::PayloadError::OffsetOutOfCode } })
          == "precompiled code refused: the object's code fails its structure checks (OffsetOutOfCode)");
}

TEST_CASE("Engine.executionEngineNamesRoundTrip")
{
    auto const last = static_cast<int>(isoline::runtime::LastExecutionEngine);
    for (auto const index: std::views::iota(0, last + 1))
    {
        auto const engine = static_cast<ExecutionEngine>(index);
        auto const name = isoline::api::executionEngineName(engine);
        INFO(name);
        CHECK(isoline::api::parseExecutionEngine(name) == engine);
    }
    CHECK(isoline::api::executionEngineName(ExecutionEngine::Compiled) == "compiled");
}

TEST_CASE("Engine.parseExecutionEngineRefusesAnUnknownName")
{
    auto const unknown = std::unexpected { isoline::api::EngineNameError::Unknown };
    CHECK(isoline::api::parseExecutionEngine("turbo") == unknown);
    CHECK(isoline::api::parseExecutionEngine("") == unknown);
    CHECK(isoline::api::parseExecutionEngine("Compiled") == unknown);
}

TEST_CASE("Engine.loadTakesACancellation")
{
    // A load whose cancellation was cancelled compiles nothing on the compiled engine: CompileRefused,
    // Cancelled. The interpreters' loads do not poll it; one not cancelled loads as load() does.
    auto cancelled = isoline::api::LoadCancellation {};
    cancelled.cancel();
    auto const running = isoline::api::LoadCancellation {};
    auto const compiledEngine = Engine { compiledConfig() };
    if (hostRunsCompiledCode())
    {
        auto const refused = compiledEngine.load(addModuleBytes(), cancelled);
        REQUIRE_FALSE(refused.has_value());
        auto const* const compileRefused = std::get_if<isoline::api::CompileRefused>(&refused.error());
        REQUIRE(compileRefused != nullptr);
        CHECK(compileRefused->error.code == isoline::api::CompileErrorCode::Cancelled);
        CHECK(compiledEngine.load(addModuleBytes(), running).has_value());
    }
    auto const interpreter = Engine { EngineConfig {} };
    CHECK(interpreter.load(addModuleBytes(), cancelled).has_value());
}

TEST_CASE("Engine.compiledLoadsAndRuns")
{
    auto const engine = Engine { compiledConfig() };
    auto const loaded = engine.load(addModuleBytes());
    if (!hostRunsCompiledCode())
    {
        CHECK(unavailableOf(loaded) == hostUnavailability());
        return;
    }
    REQUIRE(loaded.has_value());
    CHECK(loaded->engine() == compiledConfig().identity());
    // Sealed straight from the compile's code buffer: the module keeps the metadata, not a copy of the code.
    auto const& compiled =
        std::static_pointer_cast<isoline::execution::CompiledModuleCode const>(loaded->code())->compiled();
    CHECK(compiled.code.empty());
    CHECK(compiled.codeBytes > 0);
    CHECK(addsTwoAndThree(engine, *loaded) == 5);
}

TEST_CASE("Engine.compiledLoadsAndRunsWithAnUnreadCpuFeature")
{
    // An engine named a CPU feature no lowering reads compiles for its identity's target, of the features a
    // lowering reads (isoline#108). Its target and its compile configuration both come from that identity:
    // one built from the named features instead disagreed with the configuration, and the compiler aborted
    // (Compiler.cpp's precondition). The module it loads runs, and is the module an engine named only the
    // read features loads. Since AVX-VNNI's rows (P5b Task 23b), every x86-64 feature the probe knows is
    // read, so the case runs only where a future feature is still unread.
    if (isoline::HostArchitecture != isoline::compiler::machine::Architecture::X64)
        SKIP("not an x86-64 host: every arm64 feature is one a lowering reads");
    if (!hostRunsCompiledCode())
        SKIP("this host runs no compiled code");
    auto const probed = isoline::api::HostCpuFeatureProbe {}.features();
    auto const read = isoline::compiler::machine::readByLowering(probed);
    if (read == probed)
        SKIP("every feature this CPU has is one a lowering reads");
    auto named = compiledConfig();
    named.cpuFeatures = probed;
    auto readOnly = named;
    readOnly.cpuFeatures = read;
    REQUIRE(named.cpuFeatures != readOnly.cpuFeatures);
    CHECK(named.identity() == readOnly.identity());
    auto const engine = Engine { named };
    auto const loaded = engine.load(addModuleBytes());
    REQUIRE(loaded.has_value());
    CHECK(addsTwoAndThree(engine, *loaded) == 5);
}

TEST_CASE("Engine.compiledLoadsAndRunsOnArm64")
{
    // The arm64 backend is offered: an engine given the probe's features compiles add and runs it, unless
    // this build's float row cannot pin FPCR (MSVC on arm64), where every load is refused.
    if (isoline::HostArchitecture != isoline::compiler::machine::Architecture::Arm64)
        SKIP("not an arm64 host");
    auto const config = compiledConfig();
    REQUIRE(config.cpuFeatures.has_value());
    CHECK(isoline::compiler::machine::extendsOnly(*config.cpuFeatures,
                                                  isoline::compiler::machine::Architecture::Arm64));
    auto const engine = Engine { config };
    auto const loaded = engine.load(addModuleBytes());
    if constexpr (isoline::HostFloatEnvironmentPinning == isoline::runtime::FloatEnvironmentPinning::Portable)
    {
        CHECK(unavailableOf(loaded) == isoline::api::EngineUnavailableReason::FloatEnvironmentUnpinned);
        return;
    }
    REQUIRE(hostRunsCompiledCode());
    REQUIRE(loaded.has_value());
    CHECK(addsTwoAndThree(engine, *loaded) == 5);
}

TEST_CASE("Engine.compiledOffersEveryFeature")
{
    // compiledFeatures() is the widest set the compiled engine is constructed with: every feature since P5b
    // Task 28, the P5b-c gate, flipped SIMD and relaxed SIMD, so a compiled engine loads what the other
    // engines do with any feature set, a SIMD module included; and garbage collection since P20b Task 26.
    constexpr auto Compiled = FeatureSet::all();
    static_assert(isoline::api::compiledFeatures() == Compiled);
    auto const engine = Engine { compiledConfig() };
    CHECK(engine.config().features == Compiled);
    auto const simd = engine.load(v128ConstBytes());
    if (hostRunsCompiledCode())
        CHECK(simd.has_value());
}

TEST_CASE("Engine.deterministicCompiledNeedsAFittingGrant")
{
    // The other half is Contract.Engine.deterministicCompiledNeedsAFittingGrant: default limits need about
    // 137 MiB of native stack, so a Deterministic compiled engine is given limits that fit its grant.
    auto config = compiledConfig();
    config.mode = ExecutionMode::Deterministic;
    config.store.maxStackValues = 4'096;
    config.store.maxCallDepth = 500;
    config.store.maxNestedInvocations = 4;
    if (auto const rule = isoline::api::hostFrameRule())
        CHECK(
            isoline::api::requiredNativeStack(*rule, config.store, isoline::compiler::machine::WideValues::No)
            <= config.nativeStackBytes);
    auto const engine = Engine { config };
    CHECK(engine.config().mode == ExecutionMode::Deterministic);
    // A Production engine needs no grant of its limits: its native limit traps where it is.
    std::ignore = Engine { compiledConfig() };
}

TEST_CASE("Contract.Engine.deterministicCompiledNeedsAFittingGrant", "[.contract]")
{
    // Without a backend no frame rule sizes the grant, so none is checked: the case's subject is absent, and
    // it skips (its CTest entry's SKIP_RETURN_CODE).
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("this host runs no compiled code");
    isoline::runtime::testing::endAtContractViolation();
    auto config = compiledConfig();
    config.mode = ExecutionMode::Deterministic;
    // No other precondition of the row is left to violate (compiledFeatures() is every feature since P5b
    // Task 28): only the grant's fit ends it.
    std::ignore = Engine { config };
    FAIL("SURVIVED: a Deterministic compiled engine whose grant its limits do not fit");
}

TEST_CASE("Engine.compiledRowAdmitsWhatItCompiles")
{
    // The compiled row's admission, asked directly: what Engine's constructor requires of a configuration
    // (the contract cases above end the process at that Require; this is the predicate itself).
    auto const& row = *isoline::api::engines::rowOf(ExecutionEngine::Compiled);
    CHECK(row.admits(compiledConfig()));
    // Every feature set: the compiler compiles every feature since P5b Task 28.
    auto wasm3 = compiledConfig();
    wasm3.features = FeatureSet::wasm3();
    CHECK(row.admits(wasm3));
    // Debug code is the interpreter's alone.
    auto debug = compiledConfig();
    debug.debugCode = isoline::api::DebugCode::Emitted;
    CHECK_FALSE(row.admits(debug));
    auto const rule = isoline::api::hostFrameRule();
    if (!rule)
        SKIP("no frame rule on this host: no Deterministic grant is checked");
    auto tooSmall = compiledConfig();
    tooSmall.mode = ExecutionMode::Deterministic;
    tooSmall.nativeStackBytes =
        isoline::api::requiredNativeStack(*rule, tooSmall.store, isoline::compiler::machine::WideValues::No)
        - 1;
    CHECK_FALSE(row.admits(tooSmall));
    tooSmall.nativeStackBytes += 1;
    CHECK(row.admits(tooSmall));
}

namespace
{

/// What a recording factory's builds were: how many, and the virtual memory the last was built over.
struct CodeMemoryBuilds
{
    uint32_t count = 0; ///< How often the factory was asked to build one.
    std::shared_ptr<isoline::platform::IVirtualMemory> virtualMemory = nullptr; ///< The last one's.
};

/// What a code memory factory answers, given nothing.
using CodeMemoryAnswer =
    std::expected<std::shared_ptr<isoline::api::ICodeMemory>, isoline::api::CodeMemoryError>;

/// A factory that records each build into @p builds and answers what @p answer makes.
isoline::api::CodeMemoryFactory recordingFactory(CodeMemoryBuilds& builds, CodeMemoryAnswer (*answer)())
{
    return [&builds, answer](std::shared_ptr<isoline::platform::IVirtualMemory> virtualMemory) {
        ++builds.count;
        builds.virtualMemory = std::move(virtualMemory);
        return answer();
    };
}

/// Refuses as a system whose instruction cache cannot be synchronized does.
CodeMemoryAnswer refusedAnswer()
{
    return std::unexpected { isoline::api::CodeMemoryError::InstructionCacheSyncRefused };
}

/// Refuses as a platform without code memory does.
CodeMemoryAnswer unavailableAnswer()
{
    return std::unexpected { isoline::api::CodeMemoryError::Unavailable };
}

/// A code memory whose code reports its landing pads Enforced.
CodeMemoryAnswer enforcingAnswer()
{
    return std::make_shared<isoline::execution::testing::BranchTargetReportingCodeMemory>(
        isoline::api::BranchTargetState::Enforced);
}

} // namespace

TEST_CASE("Engine.codeMemoryFromItsFactory")
{
    // A compiled engine without a code memory builds one through its factory, once, in its constructor; a
    // factory's refusal is every load's EngineUnavailable, as a refused seal is.
    if (!hostRunsCompiledCode())
        SKIP("no compiled backend on this host: every load is NoBackendForHost");
    auto builds = CodeMemoryBuilds {};
    SECTION("a refused code memory: CodeMemoryRefused")
    {
        auto config = compiledConfig();
        config.codeMemoryFactory = recordingFactory(builds, &refusedAnswer);
        config.virtualMemory = std::make_shared<isoline::platform::SystemVirtualMemory>();
        auto const engine = Engine { config };
        CHECK(builds.count == 1);
        CHECK(builds.virtualMemory == config.virtualMemory);
        CHECK(unavailableOf(engine.load(addModuleBytes()))
              == isoline::api::EngineUnavailableReason::CodeMemoryRefused);
        CHECK(unavailableOf(engine.load(addModuleBytes()))
              == isoline::api::EngineUnavailableReason::CodeMemoryRefused);
        CHECK(builds.count == 1);
    }
    SECTION("a platform without code memory: NoBackendForHost")
    {
        auto config = compiledConfig();
        config.codeMemoryFactory = recordingFactory(builds, &unavailableAnswer);
        CHECK(unavailableOf(Engine { config }.load(addModuleBytes()))
              == isoline::api::EngineUnavailableReason::NoBackendForHost);
    }
    SECTION("a code memory given: the factory is never asked")
    {
        auto config = compiledConfig();
        config.codeMemoryFactory = recordingFactory(builds, &refusedAnswer);
        config.codeMemory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Granted);
        CHECK(Engine { config }.load(addModuleBytes()).has_value());
        auto interpreter = EngineConfig { .codeMemoryFactory = recordingFactory(builds, &refusedAnswer) };
        std::ignore = Engine { interpreter };
        CHECK(builds.count == 0);
    }
    SECTION("the module reports what its sealed code does of its landing pads")
    {
        auto config = compiledConfig();
        config.codeMemoryFactory = recordingFactory(builds, &enforcingAnswer);
        auto const enforced = Engine { config }.load(addModuleBytes());
        REQUIRE(enforced.has_value());
        CHECK(enforced->branchTargets() == isoline::api::BranchTargetState::Enforced);
        // The system's: what it makes of this host's pads (arm64 Linux's BTI, none elsewhere).
        auto const system = Engine { compiledConfig() }.load(addModuleBytes());
        REQUIRE(system.has_value());
        auto const target = isoline::compiler::machine::createTarget(
            isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Production, {}).target);
        REQUIRE(target.has_value());
        CHECK(system->branchTargets()
              == isoline::execution::testing::systemBranchTargetStateOf((*target)->branchTargets()));
        // The interpreters' code carries none either.
        for (auto const engine: { ExecutionEngine::Reference, ExecutionEngine::Interpreter })
        {
            auto const interpreted = Engine { EngineConfig { .engine = engine } }.load(addModuleBytes());
            REQUIRE(interpreted.has_value());
            CHECK(interpreted->branchTargets() == isoline::api::BranchTargetState::NotRequested);
        }
        // The state is the sealing's, not the engine's: both engines share one identity.
        CHECK(enforced->engine() == system->engine());
    }
}

TEST_CASE("Engine.compiledNeedsCpuFeatures")
{
    // The embedder names the CPU features; none given refuses every load, before any code is compiled.
    auto config = compiledConfig();
    config.cpuFeatures = std::nullopt;
    auto const loaded = Engine { config }.load(addModuleBytes());
    CHECK(unavailableOf(loaded)
          == (hostRunsCompiledCode() ? isoline::api::EngineUnavailableReason::CpuFeaturesNotGiven
                                     : hostUnavailability()));
    CHECK_FALSE(isoline::api::isImplementationLimit(loaded.error()));
    CHECK_FALSE(isoline::api::requiredFeature(loaded.error()).has_value());
}

TEST_CASE("Engine.checkCompiledHereAnswersForTheConfigsOwnProbe")
{
    // The public check the tool asks before it opens a key or a cache: it answers for the configuration's own
    // probe, as a compiled load of it does.
    using isoline::api::CpuFeature;
    using isoline::api::CpuFeatures;
    auto config = compiledConfig();
    SECTION("the host's own CPU")
    {
        auto const checked = isoline::api::checkCompiledHere(config);
        if (hostRunsCompiledCode())
            CHECK(checked.has_value());
        else
        {
            REQUIRE_FALSE(checked.has_value());
            auto const* const unavailable = std::get_if<isoline::api::EngineUnavailable>(&checked.error());
            REQUIRE(unavailable != nullptr);
            CHECK(unavailable->reason == hostUnavailability());
        }
    }
    SECTION("a CPU without a feature the configuration names")
    {
        config.cpuFeatures = CpuFeatures {}.with(CpuFeature::Lzcnt);
        config.cpuProbe = std::make_shared<FakeCpu>(CpuFeatures {}.with(CpuFeature::Popcnt));
        auto const checked = isoline::api::checkCompiledHere(config);
        REQUIRE_FALSE(checked.has_value());
        auto const* const unavailable = std::get_if<isoline::api::EngineUnavailable>(&checked.error());
        REQUIRE(unavailable != nullptr);
        CHECK(unavailable->reason
              == (hostRunsCompiledCode() ? isoline::api::EngineUnavailableReason::MissingCpuFeatures
                                         : hostUnavailability()));
    }
}

TEST_CASE("Engine.refusesFeaturesTheCpuLacks")
{
    using isoline::api::CpuFeature;
    using isoline::api::CpuFeatures;
    auto config = compiledConfig();
    config.cpuFeatures = CpuFeatures {}.with(CpuFeature::Lzcnt);
    SECTION("a CPU without LZCNT")
    {
        config.cpuProbe = std::make_shared<FakeCpu>(CpuFeatures {}.with(CpuFeature::Popcnt));
        auto const loaded = Engine { config }.load(addModuleBytes());
        CHECK(unavailableOf(loaded)
              == (hostRunsCompiledCode() ? isoline::api::EngineUnavailableReason::MissingCpuFeatures
                                         : hostUnavailability()));
    }
    SECTION("a CPU of more than the configuration names")
    {
        config.cpuProbe =
            std::make_shared<FakeCpu>(CpuFeatures {}.with(CpuFeature::Lzcnt).with(CpuFeature::Popcnt));
        auto const host =
            isoline::api::engines::checkCompiledHost(config,
                                                     isoline::compiler::machine::targetRows(),
                                                     isoline::compiler::machine::Architecture::X64,
                                                     Pinned,
                                                     config.cpuProbe->features());
        CHECK(host.has_value());
    }
    SECTION("the checks' order: the backend, the float row, then the features given, then the CPU's")
    {
        namespace engines = isoline::api::engines;
        using isoline::runtime::FloatEnvironmentPinning;
        constexpr auto X64 = isoline::compiler::machine::Architecture::X64;
        auto const none = CpuFeatures {};
        auto const unavailable = [](std::expected<void, isoline::api::EngineUnavailable> const& checked) {
            REQUIRE_FALSE(checked.has_value());
            return checked.error().reason;
        };
        // A universal macOS build: no host architecture, and the portable row. The backend is asked first.
        CHECK(unavailable(engines::checkCompiledHost(config,
                                                     isoline::compiler::machine::targetRows(),
                                                     std::nullopt,
                                                     FloatEnvironmentPinning::Portable,
                                                     none))
              == isoline::api::EngineUnavailableReason::NoBackendForHost);
        auto unnamed = config;
        unnamed.cpuFeatures = std::nullopt;
        CHECK(unavailable(engines::checkCompiledHost(unnamed,
                                                     isoline::compiler::machine::targetRows(),
                                                     X64,
                                                     FloatEnvironmentPinning::Portable,
                                                     none))
              == isoline::api::EngineUnavailableReason::FloatEnvironmentUnpinned);
        CHECK(unavailable(engines::checkCompiledHost(
                  unnamed, isoline::compiler::machine::targetRows(), X64, Pinned, none))
              == isoline::api::EngineUnavailableReason::CpuFeaturesNotGiven);
        CHECK(unavailable(engines::checkCompiledHost(
                  config, isoline::compiler::machine::targetRows(), X64, Pinned, none))
              == isoline::api::EngineUnavailableReason::MissingCpuFeatures);
    }
}

TEST_CASE("Engine.refusesCompiledWithAPortableFloatRow")
{
    // A host whose float row does not pin the control register (MSVC on arm64) runs no compiled code: its
    // code would run under whatever FPCR the host left. A fake portable row on every host, then this build's
    // own row.
    using isoline::runtime::FloatEnvironmentPinning;
    auto const config = compiledConfig();
    for (auto const& row: isoline::compiler::machine::targetRows())
    {
        CAPTURE(row.architecture);
        auto const features = isoline::compiler::machine::featuresOf(row.architecture);
        auto rowConfig = config;
        rowConfig.cpuFeatures = features;
        auto const portable =
            isoline::api::engines::checkCompiledHost(rowConfig,
                                                     isoline::compiler::machine::targetRows(),
                                                     row.architecture,
                                                     FloatEnvironmentPinning::Portable,
                                                     features);
        REQUIRE_FALSE(portable.has_value());
        CHECK(portable.error().reason == isoline::api::EngineUnavailableReason::FloatEnvironmentUnpinned);
        CHECK(isoline::api::engines::checkCompiledHost(
                  rowConfig, isoline::compiler::machine::targetRows(), row.architecture, Pinned, features)
                  .has_value());
    }
    // What the build's row is, read from the row itself (never from the CMake constant the engine checks), so
    // that a portable row compiled under a Pinned constant is caught.
    auto const loaded = Engine { config }.load(addModuleBytes());
    if (isoline::compiler::machine::offeredTargetRowOf(isoline::HostArchitecture) == nullptr)
        CHECK(unavailableOf(loaded) == isoline::api::EngineUnavailableReason::NoBackendForHost);
    else if (isoline::runtime::pinningOf(isoline::runtime::hostFloatControlLayout())
             == FloatEnvironmentPinning::Portable)
        CHECK(unavailableOf(loaded) == isoline::api::EngineUnavailableReason::FloatEnvironmentUnpinned);
    else
        CHECK(loaded.has_value());
}

TEST_CASE("Engine.refusesGuardModeOnABackendWithholdingIt")
{
    // A guard-mode engine on a host whose backend generates no guard-page code is refused at the engine,
    // before any compile, with the reason named: a row double that withholds it, beside the same row
    // offering it. An explicit-checks engine runs on either.
    using isoline::compiler::machine::GuardPageOffer;
    auto config = compiledConfig();
    for (auto const& row: isoline::compiler::machine::targetRows())
    {
        CAPTURE(row.architecture);
        auto const features = isoline::compiler::machine::featuresOf(row.architecture);
        config.cpuFeatures = features;
        auto withholding = row;
        withholding.guardPages = GuardPageOffer::Withheld;
        auto offering = row;
        offering.guardPages = GuardPageOffer::Offered;
        auto const checked = [&](isoline::compiler::machine::TargetRow const& rowDouble) {
            return isoline::api::engines::checkCompiledHost(
                config, std::span { &rowDouble, 1 }, row.architecture, Pinned, features);
        };
        config.guardPages = isoline::api::GuardPageMode {};
        auto const withheld = checked(withholding);
        REQUIRE_FALSE(withheld.has_value());
        CHECK(withheld.error().reason == isoline::api::EngineUnavailableReason::GuardPagesWithheld);
        CHECK(checked(offering).has_value());
        config.guardPages = std::nullopt;
        CHECK(checked(withholding).has_value());
    }
}

TEST_CASE("Engine.refusesCsscTheCpuLacks")
{
    // arm64's one gated feature: a configuration naming FEAT_CSSC on a CPU without it is refused before any
    // code is compiled, on every host's checks and through the engine, with the reason named.
    using isoline::api::CpuFeature;
    using isoline::api::CpuFeatures;
    auto config = compiledConfig();
    config.cpuFeatures = CpuFeatures {}.with(CpuFeature::Cssc);
    auto const withoutCssc = CpuFeatures {};
    auto const checked =
        isoline::api::engines::checkCompiledHost(config,
                                                 isoline::compiler::machine::targetRows(),
                                                 isoline::compiler::machine::Architecture::Arm64,
                                                 Pinned,
                                                 withoutCssc);
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error().reason == isoline::api::EngineUnavailableReason::MissingCpuFeatures);
    CHECK(isoline::api::engines::checkCompiledHost(config,
                                                   isoline::compiler::machine::targetRows(),
                                                   isoline::compiler::machine::Architecture::Arm64,
                                                   Pinned,
                                                   withoutCssc.with(CpuFeature::Cssc))
              .has_value());
    config.cpuProbe = std::make_shared<FakeCpu>(withoutCssc);
    auto const loaded = Engine { config }.load(addModuleBytes());
    // The probe lacks CSSC on every host, so a host that runs compiled code refuses it as missing (an x86-64
    // host too: the check is of the features named, before any target is made); any other is refused for
    // what it lacks first.
    CHECK(unavailableOf(loaded)
          == (hostRunsCompiledCode() ? isoline::api::EngineUnavailableReason::MissingCpuFeatures
                                     : hostUnavailability()));
}

TEST_CASE("Engine.lseModuleRefusedOnCpuWithoutLse")
{
    // A configuration naming FEAT_LSE, the atomics' single instructions, on a CPU without it (a Cortex-A53)
    // is refused as missing a feature before any code is compiled or run: never a SIGILL at the first atomic.
    using isoline::api::CpuFeature;
    using isoline::api::CpuFeatures;
    auto config = compiledConfig();
    config.cpuFeatures = CpuFeatures {}.with(CpuFeature::Lse);
    auto const withoutLse = CpuFeatures {}.with(CpuFeature::Cssc);
    auto const checked =
        isoline::api::engines::checkCompiledHost(config,
                                                 isoline::compiler::machine::targetRows(),
                                                 isoline::compiler::machine::Architecture::Arm64,
                                                 Pinned,
                                                 withoutLse);
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error().reason == isoline::api::EngineUnavailableReason::MissingCpuFeatures);
    CHECK(isoline::api::engines::checkCompiledHost(config,
                                                   isoline::compiler::machine::targetRows(),
                                                   isoline::compiler::machine::Architecture::Arm64,
                                                   Pinned,
                                                   withoutLse.with(CpuFeature::Lse))
              .has_value());
    config.cpuProbe = std::make_shared<FakeCpu>(withoutLse);
    auto const loaded = Engine { config }.load(addModuleBytes());
    CHECK(unavailableOf(loaded)
          == (hostRunsCompiledCode() ? isoline::api::EngineUnavailableReason::MissingCpuFeatures
                                     : hostUnavailability()));
}

TEST_CASE("Engine.compiledRefusalsAreValues")
{
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host: every load is refused");
    SECTION("executable memory refused")
    {
        auto config = compiledConfig();
        auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Refused);
        config.codeMemory = memory;
        auto const loaded = Engine { config }.load(addModuleBytes());
        CHECK(unavailableOf(loaded) == isoline::api::EngineUnavailableReason::CodeMemoryRefused);
        CHECK(loaded.error()
              == LoadError { isoline::api::EngineUnavailable {
                  isoline::api::EngineUnavailableReason::CodeMemoryRefused } });
        CHECK(loaded.error()
              != LoadError { isoline::api::EngineUnavailable {
                  isoline::api::EngineUnavailableReason::NoBackendForHost } });
        CHECK(memory->seals() == 1);
    }
    SECTION("the compile draws on the lowering memory")
    {
        // The compile's arena is drawn from EngineConfig::loweringMemory, as the fast engine's lowering is.
        auto config = compiledConfig();
        auto const upstream = std::make_shared<std::pmr::monotonic_buffer_resource>();
        config.loweringMemory = upstream;
        auto const loaded = Engine { config }.load(addModuleBytes());
        REQUIRE(loaded.has_value());
        CHECK(loaded->code() != nullptr);
    }
    SECTION("the compile budget")
    {
        auto config = compiledConfig();
        config.load.maxCompileBytes = 1'024;
        auto const loaded = Engine { config }.load(addModuleBytes());
        REQUIRE_FALSE(loaded.has_value());
        auto const* const exceeded = std::get_if<CompileLimitExceeded>(&loaded.error());
        REQUIRE(exceeded != nullptr);
        CHECK(exceeded->kind == isoline::api::CompileLimit::Budget);
        CHECK(exceeded->codeIndex == 0);
        CHECK(exceeded->limit == 1'024);
        CHECK(exceeded->requested > exceeded->limit);
        CHECK(isoline::api::isImplementationLimit(loaded.error()));
    }
    SECTION("one of the compiler's caps")
    {
        auto config = compiledConfig();
        config.compile.maxFunctionBodyUnits = 1;
        auto const loaded = Engine { config }.load(addModuleBytes());
        REQUIRE_FALSE(loaded.has_value());
        auto const* const refused = std::get_if<isoline::api::CompileRefused>(&loaded.error());
        REQUIRE(refused != nullptr);
        CHECK(refused->error.code == isoline::api::CompileErrorCode::FunctionTooLarge);
        CHECK(refused->error.function == 0);
        CHECK(isoline::api::isImplementationLimit(loaded.error()));
        CHECK_FALSE(isoline::api::requiredFeature(loaded.error()).has_value());
    }
    SECTION("how each compile error is reported")
    {
        using isoline::api::CompileError;
        using isoline::api::CompileErrorCode;
        namespace engines = isoline::api::engines;
        auto const budget = engines::loadErrorOf(
            CompileError { .code = CompileErrorCode::BudgetExceeded, .requested = 9, .limit = 8 });
        CHECK(budget
              == LoadError { CompileLimitExceeded { .codeIndex = isoline::api::ModuleLevel,
                                                    .requested = 9,
                                                    .limit = 8,
                                                    .kind = isoline::api::CompileLimit::Budget } });
        CHECK(engines::loadErrorOf(CompileError { .code = CompileErrorCode::HostMemoryExhausted })
              == LoadError { isoline::api::HostMemoryExhausted {} });
        // The backend refusing the host's own description is the engine's unavailability, not the module's.
        CHECK(engines::targetRefusalOf(CompileError { .code = CompileErrorCode::UnsupportedTarget })
              == LoadError {
                  isoline::api::EngineUnavailable { isoline::api::EngineUnavailableReason::TargetRefused } });
        auto const deferred =
            CompileError { .code = CompileErrorCode::UnsupportedFeature, .feature = Feature::Simd };
        CHECK(engines::loadErrorOf(deferred) == LoadError { isoline::api::CompileRefused { deferred } });
        // A deferred feature is no limit, nor one enabling a feature lifts: the compiler refuses it by use.
        CHECK_FALSE(isoline::api::isImplementationLimit(engines::loadErrorOf(deferred)));
        CHECK_FALSE(isoline::api::requiredFeature(engines::loadErrorOf(deferred)).has_value());
    }
}

TEST_CASE("Engine.sealsOncePerModule")
{
    // One compiled module, instantiated by 8 stores on 8 threads: it was compiled and sealed once, when it
    // loaded, and every instance runs that code.
    if (!hostRunsCompiledCode())
        SKIP("no compiled backend on this host");
    namespace contract = isoline::api::testing::contract;
    constexpr auto Threads = 8U;
    auto config = compiledConfig();
    auto const memory = std::make_shared<CountingCodeMemory>(CountingCodeMemory::Sealing::Granted);
    config.codeMemory = memory;
    auto const engine = Engine { config };
    auto const module = engine.load(addModuleBytes());
    REQUIRE(module.has_value());
    CHECK(memory->seals() == 1);
    auto const instantiate = [&] {
        auto allocator = isoline::api::HeapMemoryAllocator {};
        auto store = isoline::api::Store { engine, allocator };
        auto const instance = store.instantiate(*module, isoline::api::Imports {});
        if (!instance)
            return int32_t { -1 };
        auto const add = instance->function("add");
        auto results = std::array<isoline::api::Value, 1> {};
        auto const arguments =
            std::array<isoline::api::Value, 2> { isoline::api::I32 { 40 }, isoline::api::I32 { 2 } };
        if (!add || !instance->call(*add, arguments, results))
            return int32_t { -1 };
        return static_cast<int32_t>(std::get<isoline::api::I32>(results[0]).bits);
    };
    auto workers = std::vector<std::unique_ptr<contract::Worker<int32_t>>> {};
    for ([[maybe_unused]] auto const thread: std::views::iota(0U, Threads))
        workers.push_back(std::make_unique<contract::Worker<int32_t>>(instantiate));
    for (auto const& worker: workers)
        CHECK(worker->result("a compiled store's thread") == 42);
    CHECK(memory->seals() == 1);
}

TEST_CASE("Engine.identityCoversCompileConfig")
{
    // P8 D1's dimensions: what the compiled engine's code depends on is its identity; the interpreters'
    // ignore it, and the limits of loading and of stores are no part of any.
    auto const base = compiledConfig();
    auto spectre = base;
    spectre.spectre = isoline::api::SpectreGuard::Disabled;
    CHECK(spectre.identity() != base.identity());
    auto features = base;
    features.cpuFeatures = isoline::api::CpuFeatures {}.with(isoline::api::CpuFeature::Bmi1);
    CHECK(features.identity() != base.identity());
    auto limits = base;
    limits.compile.maxFunctionInstructions = 1;
    CHECK(limits.identity() != base.identity());
    auto mode = base;
    mode.mode = ExecutionMode::Deterministic;
    CHECK(mode.identity() != base.identity());
    // An engine given no CPU features loads nothing; its identity names the empty set.
    auto unnamed = base;
    unnamed.cpuFeatures = std::nullopt;
    CHECK(unnamed.identity().target.features == isoline::api::CpuFeatures {});
    CHECK(base.identity().spectre == isoline::api::SpectreGuard::Enabled);
    REQUIRE(base.cpuFeatures.has_value());
    // Of the features it names, those a lowering reads (isoline#108).
    CHECK(base.identity().target.features == isoline::compiler::machine::readByLowering(*base.cpuFeatures));
    CHECK(base.identity().compileLimits == isoline::api::CompileLimits {});
    CHECK_FALSE(base.identity().dispatch.has_value());
    auto budget = base;
    budget.load.maxCompileBytes = 1;
    budget.store.maxCallDepth = 1;
    budget.nativeStackBytes = 1;
    CHECK(budget.identity() == base.identity());
    for (auto const engine: { ExecutionEngine::Reference, ExecutionEngine::Interpreter })
    {
        auto interpreter = spectre;
        interpreter.engine = engine;
        auto other = limits;
        other.engine = engine;
        CHECK(interpreter.identity() == other.identity());
        CHECK(interpreter.identity().spectre == isoline::api::SpectreGuard::Enabled);
        CHECK(interpreter.identity().target == isoline::api::InterpretedTarget);
        CHECK(interpreter.identity().compileLimits == isoline::api::CompileLimits {});
    }
}

TEST_CASE("Engine.identityCoversTheTarget")
{
    // P8 D1: what the compiled engine's code is made for is its identity: the CPU features named, and the
    // operating-system ABI, which an EngineConfig takes from the host and an embedder names in its inputs.
    auto base = compiledConfig();
    base.cpuFeatures = isoline::api::CpuFeatures {};
    auto lzcnt = base;
    lzcnt.cpuFeatures = isoline::api::CpuFeatures {}.with(isoline::api::CpuFeature::Lzcnt);
    CHECK(lzcnt.identity() != base.identity());
    CHECK(lzcnt.identity().target.features.contains(isoline::api::CpuFeature::Lzcnt));
    CHECK(base.identity().target.abi == isoline::HostOperatingSystemAbi);
    auto const inputs = [](isoline::compiler::machine::OperatingSystemAbi abi) {
        return isoline::api::IdentityInputs {
            .engine = ExecutionEngine::Compiled,
            .target = isoline::compiler::machine::TargetDescription { .abi = abi },
        };
    };
    CHECK(isoline::api::identityOf(inputs(isoline::compiler::machine::OperatingSystemAbi::SystemV))
          != isoline::api::identityOf(inputs(isoline::compiler::machine::OperatingSystemAbi::Windows)));
    CHECK(isoline::api::identityOf(inputs(isoline::compiler::machine::OperatingSystemAbi::SystemV))
          != isoline::api::identityOf(inputs(isoline::compiler::machine::OperatingSystemAbi::Apple)));
}

TEST_CASE("Engine.identityCoversTheGuardLayout")
{
    // One representation: explicit checks have no layout, guard pages have theirs, and two layouts differing
    // in their reservation differ. The fault handler is no part of it.
    constexpr auto MiB = uint64_t { 1 } << 20;
    auto const guarded = [](isoline::runtime::MemoryLayout layout) {
        auto config = compiledConfig();
        config.guardPages = isoline::api::GuardPageMode { .layout = layout };
        return config.identity();
    };
    auto const parity =
        isoline::runtime::MemoryLayout { .reservationBytes = 4096 * MiB, .guardBytes = 32 * MiB };
    auto const capped =
        isoline::runtime::MemoryLayout { .reservationBytes = 32 * MiB, .guardBytes = 32 * MiB };
    auto const explicitChecks = compiledConfig().identity();
    CHECK_FALSE(explicitChecks.guardLayout.has_value());
    CHECK(guarded(parity) != explicitChecks);
    CHECK(guarded(parity) != guarded(capped));
    CHECK(guarded(parity).guardLayout == parity);
    CHECK(guarded(capped).guardLayout == capped);
}

TEST_CASE("Engine.identityIgnoresLoadLimits")
{
    // What a module loads under is no part of what its code is (P3's rule, kept): every engine's identity is
    // the same whatever its load limits.
    for (auto const engine:
         { ExecutionEngine::Reference, ExecutionEngine::Interpreter, ExecutionEngine::Compiled })
    {
        auto base = compiledConfig();
        base.engine = engine;
        auto smaller = base;
        smaller.load.maxModuleBytes = 1;
        CHECK(smaller.identity() == base.identity());
    }
}

TEST_CASE("Engine.threadsInstructionsFollowTheEngineRow")
{
    // Through the public API: a module using any threads instruction, the fence included, loads on every
    // engine, whose rows leave threads runnable: both interpreters, under all(), and the compiled engine,
    // which compiles threads since P21b (compiler::compiledFeatures()), where this host runs compiled code:
    // there in a module of the instruction's function and its memory alone, as the interpreters' fixture
    // module declares a tag, which the compiled engine defers to P5b.
    using isoline::binary::OpcodeTable;
    using isoline::binary::testing::fixtureOf;
    using isoline::binary::testing::isThreadsRow;
    using isoline::binary::testing::moduleOf;
    CHECK(isoline::compiler::compiledFeatures().has(isoline::Feature::Threads));
    auto const compiledModuleOf = [](isoline::binary::testing::OpcodeRowFixture const& fixture) {
        auto builder = isoline::binary::testing::ModuleBuilder {};
        builder.type(isoline::binary::FuncType { .params = fixture.params, .results = fixture.results })
            .function(0, {}, fixture.body)
            .memory(isoline::binary::Limits { .min = 1, .max = std::nullopt });
        return builder.build();
    };
    for (auto const engineKind:
         { ExecutionEngine::Reference, ExecutionEngine::Interpreter, ExecutionEngine::Compiled })
    {
        auto const isCompiled = engineKind == ExecutionEngine::Compiled;
        if (isCompiled && !hostRunsCompiledCode())
            continue;
        auto const engine =
            Engine { isCompiled ? compiledConfig()
                                : EngineConfig { .features = FeatureSet::all(), .engine = engineKind } };
        CHECK_FALSE(isoline::api::engines::rowOf(engineKind)->unrunnable.has(isoline::Feature::Threads));
        for (auto const& row: OpcodeTable)
        {
            if (!isThreadsRow(row.opcode))
                continue;
            INFO(row.text);
            auto const fixture = fixtureOf(row);
            CHECK(
                engine.load(isCompiled ? compiledModuleOf(fixture) : moduleOf(fixture).build()).has_value());
        }
    }
}

TEST_CASE("Engine.sharedMemoryFollowsTheEngineRow")
{
    // (memory 1 1 shared), defined or imported, decodes under all() and loads on both interpreters, which run
    // threads.
    using isoline::binary::MemoryType;
    using isoline::binary::Sharing;
    using isoline::binary::testing::ModuleBuilder;
    auto const shared = MemoryType { .limits = { .min = 1, .max = 1 }, .sharing = Sharing::Shared };
    auto defined = ModuleBuilder {};
    defined.memory(shared);
    auto imported = ModuleBuilder {};
    imported.importMemory("host", "memory", shared);
    for (auto const engineKind: { ExecutionEngine::Reference, ExecutionEngine::Interpreter })
        for (auto const* builder: { &defined, &imported })
        {
            auto const engine =
                Engine { EngineConfig { .features = FeatureSet::all(), .engine = engineKind } };
            CHECK(engine.load(builder->build()).has_value());
        }
    // An invalid module, a malformed one and one past a limit are not unsupported.
    auto const engine = Engine { EngineConfig { .features = FeatureSet::all() } };
    auto unbounded = ModuleBuilder {};
    unbounded.memory(MemoryType { .limits = { .min = 1, .max = std::nullopt }, .sharing = Sharing::Shared });
    auto const invalid = engine.load(unbounded.build());
    REQUIRE_FALSE(invalid.has_value());
    CHECK_FALSE(isoline::api::isUnsupported(invalid.error()));
    auto const malformed = engine.load(std::vector<std::byte> { std::byte { 0x00 } });
    REQUIRE_FALSE(malformed.has_value());
    CHECK_FALSE(isoline::api::isUnsupported(malformed.error()));
    CHECK_FALSE(isoline::api::isUnsupported(
        isoline::api::LoadError { isoline::api::ModuleTooLarge { .bytes = 2, .limit = 1 } }));
    // An unsupported validation error is, whichever proposal an engine row leaves unrunnable: since the
    // interpreter runs threads, no row the loops above load on refuses one.
    CHECK(isoline::api::isUnsupported(isoline::api::LoadError { isoline::validate::ValidationError {
        isoline::validate::ValidationErrorCode::UnsupportedProposal } }));
}

TEST_CASE("Engine.probesWhetherTheProcessRunsOnAShadowStack")
{
    // Once, at its construction: what its compiled stores' typed entries do with the shadow-stack pointer
    // (execution::CompiledExecutorConfig::shadowStacks).
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    CHECK(engine.shadowStacks() == isoline::platform::makeSystemShadowStackStatus()->enforcement());
}

TEST_CASE("Engine.everyEngineRecordsTheContextSlotImports")
{
    // The compiled engine's code relies on the list; every other engine only records it.
    auto const bytes = isoline::text::compileText(isoline::runtime::testing::ContextSlotModule,
                                                  isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const& list = isoline::runtime::testing::ContextSlotModuleList;
    auto const cancellation = isoline::api::LoadCancellation {};
    for (auto const kind:
         { ExecutionEngine::Reference, ExecutionEngine::Interpreter, ExecutionEngine::Compiled })
    {
        if (kind == ExecutionEngine::Compiled
            && isoline::api::bestExecutionEngine().engine != ExecutionEngine::Compiled)
            continue;
        CAPTURE(isoline::api::executionEngineName(kind));
        auto const engine =
            Engine { EngineConfig { .features = isoline::api::compiledFeatures(),
                                    .engine = kind,
                                    .cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features() } };
        auto const listed = engine.load(*bytes, list, cancellation);
        REQUIRE(listed.has_value());
        CHECK(std::ranges::equal(listed->contextSlots(), list));
        auto const alone = engine.load(*bytes);
        REQUIRE(alone.has_value());
        CHECK(alone->contextSlots().empty());
        if (kind == ExecutionEngine::Compiled)
        {
            CHECK(std::ranges::equal(listed->code()->contextSlots(), list));
            CHECK(alone->code()->contextSlots().empty());
        }
    }
}

TEST_CASE("Engine.refusesContextSlotImportsThatDoNotFitTheModule")
{
    // A value on every engine and from both entries, never the end of the process: a component's loader whose
    // cache hands out another module's bytes comes here with the component's list.
    using List = std::vector<isoline::runtime::ContextSlotImport>;
    auto const bytes = isoline::text::compileText(isoline::runtime::testing::ContextSlotModule,
                                                  isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const [get, set] = isoline::runtime::testing::ContextSlotModuleList;
    auto const changed = [get, set](auto const& change) {
        auto import = set;
        change(import);
        return List { get, import };
    };

    struct Row
    {
        std::string_view name;
        List list;
    };
    auto const rows = std::vector<Row> {
        { .name = "unsorted", .list = { set, get } },
        { .name = "repeated", .list = { get, get } },
        { .name = "the module's own function", .list = { get, { .function = 2, .access = get.access } } },
        { .name = "past every function",
          .list = changed([](auto& import) { import.function = 0xFFFF'FFFF; }) },
        { .name = "of another width", .list = changed([](auto& import) {
                                          import.access.width = isoline::runtime::ContextSlotWidth::Bits64;
                                      }) },
        { .name = "of the other direction", .list = changed([](auto& import) {
                                                import.access.direction =
                                                    isoline::runtime::ContextSlotDirection::Get;
                                            }) },
        { .name = "past the last slot", .list = changed([](auto& import) { import.access.slot = 2; }) },
    };
    auto const refused = isoline::api::LoadError { isoline::api::ContextSlotImportsRefused {} };
    for (auto const kind:
         { ExecutionEngine::Reference, ExecutionEngine::Interpreter, ExecutionEngine::Compiled })
    {
        if (kind == ExecutionEngine::Compiled
            && isoline::api::bestExecutionEngine().engine != ExecutionEngine::Compiled)
            continue;
        auto const engine =
            Engine { EngineConfig { .features = isoline::api::compiledFeatures(),
                                    .engine = kind,
                                    .cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features() } };
        for (auto const& row: rows)
        {
            CAPTURE(isoline::api::executionEngineName(kind), row.name);
            auto const loaded = engine.load(*bytes, row.list, isoline::api::LoadCancellation {});
            REQUIRE_FALSE(loaded.has_value());
            CHECK(loaded.error() == refused);
            auto const precompiled = engine.precompileWithProof(*bytes, row.list);
            REQUIRE_FALSE(precompiled.has_value());
            // An engine that precompiles nothing says so first.
            CHECK((precompiled.error() == refused) == (kind == ExecutionEngine::Compiled));
        }
        // The module's own error comes first.
        auto const malformed = engine.load({}, rows[0].list, isoline::api::LoadCancellation {});
        REQUIRE_FALSE(malformed.has_value());
        CHECK(std::holds_alternative<isoline::binary::DecodeError>(malformed.error()));
    }
    CHECK_FALSE(isoline::api::isImplementationLimit(refused));
    CHECK(isoline::api::describe(refused) == "the context slot imports it was given with do not fit it");
}
