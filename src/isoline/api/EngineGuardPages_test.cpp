// SPDX-License-Identifier: Apache-2.0
// Guard-page configuration and thread preparation (EngineConfig::guardPages, Engine::prepareThread()).
#include <core/Random.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/testing/Contract.hpp>
#include <isoline/api/testing/ModuleAccess.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/AlternateSignalStack.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/FaultHandlerAccess.hpp>
#include <isoline/execution/testing/RequireGuardPages.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/FakeAlternateStack.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>
#include <isoline/platform/testing/FaultingCode.hpp>
#include <isoline/platform/testing/RecordingVirtualMemory.hpp>
#include <isoline/platform/testing/SealedFaultingCode.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;
using isoline::api::GuardPageMode;
using isoline::api::PrepareError;
using isoline::api::testing::ModuleAccess;
using isoline::api::testing::contract::callI32;
using isoline::api::testing::contract::functionOf;
using isoline::execution::FaultHandler;
using isoline::execution::FaultHandlerConfig;
using isoline::platform::AlternateStackState;
using isoline::platform::ThisPlatform;
using isoline::platform::testing::FakeAlternateStack;
using isoline::platform::testing::FakeFaultInterception;

namespace
{

/// The registers this architecture's generated code pins (PinnedRegistersTable); on a host without a backend,
/// which runs no generated code and so never reads them at a fault, x86-64's.
[[nodiscard]] isoline::compiler::machine::RegisterRoles pinnedRoles()
{
    auto const registers =
        isoline::platform::testing::pinnedRegistersOf(ThisPlatform.architecture).or_else([] {
            return isoline::platform::testing::pinnedRegistersOf(isoline::platform::Architecture::X64);
        });
    REQUIRE(registers.has_value());
    return { .executionState = registers->executionState,
             .instanceContext = registers->instanceContext,
             .framePointer = registers->framePointer };
}

/// The fault handler installed on @p interception (a named function: GCC 14 cannot parse a Catch2 assertion
/// in a lambda that initializes a member).
[[nodiscard]] std::shared_ptr<FaultHandler> installedOn(FakeFaultInterception& interception)
{
    auto installed = FaultHandler::install(FaultHandlerConfig { .roles = pinnedRoles() }, interception);
    REQUIRE(installed.has_value());
    return std::move(*installed);
}

/// A fault handler on a fake interception: guard mode's configuration without a signal.
struct FakeHandler
{
    FakeFaultInterception interception {};
    std::shared_ptr<FaultHandler> handler = installedOn(interception);
};

/// A layout of whole pages on every platform row (64 KiB pages at most).
constexpr auto WholePages = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                             .guardBytes = uint64_t { 1 } << 16 };

/// A compiled engine's configuration in guard mode with @p handler.
[[nodiscard]] EngineConfig guardConfig(std::shared_ptr<FaultHandler> handler,
                                       isoline::runtime::MemoryLayout layout = WholePages)
{
    return EngineConfig { .features = isoline::api::compiledFeatures(),
                          .engine = ExecutionEngine::Compiled,
                          .guardPages =
                              GuardPageMode { .layout = layout, .faultHandler = std::move(handler) } };
}

/// A system address space with another page size: only pageSize() differs.
class PageSizedMemory final: public isoline::platform::IVirtualMemory
{
  public:
    explicit PageSizedMemory(uint64_t pageSize) noexcept: _pageSize { pageSize } {}

    [[nodiscard]] uint64_t pageSize() const noexcept override { return _pageSize; }
    [[nodiscard]] uint64_t allocationGranularity() const noexcept override { return _pageSize; }
    [[nodiscard]] uint64_t reservableBytes() const noexcept override { return _system.reservableBytes(); }
    [[nodiscard]] isoline::platform::DecommitKind decommitKind() const noexcept override
    {
        return _system.decommitKind();
    }
    [[nodiscard]] std::expected<isoline::platform::Region, isoline::platform::VirtualMemoryFailure> reserve(
        uint64_t bytes) noexcept override
    {
        return _system.reserve(bytes);
    }
    [[nodiscard]] std::expected<void, isoline::platform::VirtualMemoryFailure> protect(
        isoline::platform::Region region, isoline::platform::Protection protection) noexcept override
    {
        return _system.protect(region, protection);
    }
    [[nodiscard]] std::expected<void, isoline::platform::VirtualMemoryFailure> release(
        isoline::platform::Region region) noexcept override
    {
        return _system.release(region);
    }

  private:
    uint64_t _pageSize;
    isoline::platform::SystemVirtualMemory _system {};
};

} // namespace

TEST_CASE("Engine.prepareThreadPerMode")
{
    // Explicit mode prepares nothing. Guard mode gives a thread without an alternate signal stack one,
    // keeps a thread's own, and sets up nothing where the system has none (Windows). Refusals are reported.
    auto const fake = FakeHandler {};
    {
        auto const engine = Engine { EngineConfig {} };
        auto const token = engine.prepareThread();
        REQUIRE(token.has_value());
        CHECK(token->empty());
    }
    struct Case
    {
        char const* name = "";
        AlternateStackState state = AlternateStackState::None;
        bool holdsAStack = false;
    };
    for (auto const& testCase: { Case { "none", AlternateStackState::None, true },
                                 Case { "an own one", AlternateStackState::Installed, false },
                                 Case { "not needed", AlternateStackState::NotNeeded, false } })
    {
        INFO(testCase.name);
        auto stacks = std::make_shared<FakeAlternateStack>();
        stacks->state = testCase.state;
        if (testCase.state == AlternateStackState::Installed)
            stacks->setting.area = isoline::platform::StackArea {
                .base = reinterpret_cast<std::byte*>(std::uintptr_t { 0x10'0000 }), .bytes = 65'536
            };
        auto config = guardConfig(fake.handler);
        config.alternateStack = stacks;
        auto const engine = Engine { config };
        {
            auto const token = engine.prepareThread();
            REQUIRE(token.has_value());
            CHECK(token->empty() != testCase.holdsAStack);
            CHECK(stacks->installs == (testCase.holdsAStack ? 1U : 0U));
        }
        CHECK(stacks->disables == (testCase.holdsAStack ? 1U : 0U));
    }
    {
        INFO("refused");
        auto stacks = std::make_shared<FakeAlternateStack>();
        stacks->refusal = 12;
        auto config = guardConfig(fake.handler);
        config.alternateStack = stacks;
        auto const token = Engine { config }.prepareThread();
        REQUIRE_FALSE(token.has_value());
        CHECK(token.error() == PrepareError::AlternateStackRefused);
    }
    {
        INFO("memory refused");
        auto const system = std::make_shared<isoline::platform::SystemVirtualMemory>();
        auto config = guardConfig(fake.handler);
        config.alternateStack = std::make_shared<FakeAlternateStack>();
        config.virtualMemory = std::make_shared<isoline::platform::testing::RecordingVirtualMemory>(
            *system, isoline::platform::testing::CallRefusal { .call = 1 });
        auto const token = Engine { config }.prepareThread();
        REQUIRE_FALSE(token.has_value());
        CHECK(token.error() == PrepareError::Unavailable);
    }
    {
        INFO("the system's");
        auto const engine = Engine { guardConfig(fake.handler) };
        auto const system = isoline::platform::makeSystemAlternateStack();
        auto const before = system->query();
        auto const beforeSetting = system->current();
        // A sanitizer's stack too small for a signal frame is replaced for the token's lifetime.
        auto const replaces =
            before == AlternateStackState::None
            || (before == AlternateStackState::Installed
                && beforeSetting.area.bytes
                       < isoline::execution::AlternateSignalStack::MinimumMultiple * system->minimumBytes());
        {
            auto const token = engine.prepareThread();
            REQUIRE(token.has_value());
            CHECK(token->empty() != replaces);
            if (replaces)
                CHECK(system->current() != beforeSetting);
        }
        CHECK(system->query() == before);
        CHECK(system->current() == beforeSetting);
        CHECK((ThisPlatform.system == isoline::platform::OperatingSystem::Windows)
              == (before == AlternateStackState::NotNeeded));
    }
}

namespace
{

/// The bytes of @p wat (Require: it compiles).
[[nodiscard]] std::vector<std::byte> wasmOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// A module whose one function loads at its argument: one fault site in guard mode.
constexpr auto OneAccess = std::string_view {
    R"((module (memory (export "memory") 1) (func (export "load") (param i32) (result i32) (i32.load (local.get 0)))
  (func (export "answer") (result i32) (i32.const 42))))"
};

/// A module that touches no memory: no fault site.
constexpr auto NoAccess =
    std::string_view { R"((module (func (export "answer") (result i32) (i32.const 42))))" };

/// @p module's sealed compiled code (Require: the compiled engine's).
[[nodiscard]] isoline::execution::CompiledModuleCode const& compiledOf(isoline::api::Module const& module)
{
    auto const* const code =
        dynamic_cast<isoline::execution::CompiledModuleCode const*>(ModuleAccess::codeOf(module).get());
    REQUIRE(code != nullptr);
    return *code;
}

/// Whether @p handler holds the code of @p module.
[[nodiscard]] bool registers(FaultHandler const& handler, isoline::api::Module const& module)
{
    auto const begin = reinterpret_cast<std::uintptr_t>(compiledOf(module).at(0));
    return isoline::execution::testing::FaultHandlerAccess::regionAt(handler, begin).has_value();
}

/// A compiled engine's configuration in guard mode with @p handler and @p layout, for this CPU.
[[nodiscard]] EngineConfig runnableGuardConfig(std::shared_ptr<FaultHandler> handler,
                                               isoline::runtime::MemoryLayout layout = WholePages)
{
    auto config = guardConfig(std::move(handler), layout);
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    return config;
}

/// A layout of a published row (MemoryLayoutTable) for a memory cap of @p maxMemoryBytes on this system.
[[nodiscard]] isoline::runtime::MemoryLayout publishedLayout(isoline::runtime::LayoutRow row,
                                                             uint64_t maxMemoryBytes = uint64_t { 1 } << 20)
{
    return isoline::runtime::layoutOf(
        row, maxMemoryBytes, isoline::platform::SystemVirtualMemory {}.pageSize());
}

} // namespace

TEST_CASE("Engine.guardModeCompilesGuardPageCode")
{
    // A guard-mode engine compiles for its layout and registers the code with its handler before the load
    // returns; the registration goes with the module.
    isoline::execution::testing::requireGuardPageCode();
    auto const fake = FakeHandler {};
    auto const engine = Engine { runnableGuardConfig(fake.handler) };
    {
        auto const loaded = engine.load(wasmOf(OneAccess));
        REQUIRE(loaded.has_value());
        auto const& compiled = compiledOf(*loaded).compiled();
        CHECK(compiled.config.boundsMode == isoline::compiler::BoundsMode::GuardPages);
        CHECK(compiled.config.layout == WholePages);
        CHECK_FALSE(compiled.faultSites.empty());
        CHECK(registers(*fake.handler, *loaded));
        CHECK(loaded->engine() == engine.config().identity());
    }
    // An explicit engine's code has no sites and registers nothing.
    auto explicitConfig = runnableGuardConfig(nullptr);
    explicitConfig.guardPages = std::nullopt;
    auto const explicitLoad = Engine { explicitConfig }.load(wasmOf(OneAccess));
    REQUIRE(explicitLoad.has_value());
    CHECK(compiledOf(*explicitLoad).compiled().config.boundsMode == isoline::compiler::BoundsMode::Explicit);
    CHECK(compiledOf(*explicitLoad).compiled().faultSites.empty());
}

TEST_CASE("Engine.registryFullRefusesTheLoad")
{
    // A handler holding one module's code: the second module with sites is refused EngineUnavailable{
    // CodeRegistryFull}, one without sites still loads (it takes no slot), and once the first goes the slot
    // is free again.
    isoline::execution::testing::requireGuardPageCode();
    auto interception = FakeFaultInterception {};
    auto handler = FaultHandler::install(FaultHandlerConfig { .maxCodeRegions = 1, .roles = pinnedRoles() },
                                         interception);
    REQUIRE(handler.has_value());
    auto const engine = Engine { runnableGuardConfig(*handler) };
    auto first = std::optional { engine.load(wasmOf(OneAccess)) };
    REQUIRE(first->has_value());
    auto const second = engine.load(wasmOf(OneAccess));
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error()
          == isoline::api::LoadError {
              isoline::api::EngineUnavailable { isoline::api::EngineUnavailableReason::CodeRegistryFull } });
    CHECK(engine.load(wasmOf(NoAccess)).has_value());
    first.reset();
    CHECK(engine.load(wasmOf(OneAccess)).has_value());
}

TEST_CASE("Engine.requiredGuardBytesFollowsTheMode")
{
    // Explicit checks need no guard, on every engine; guard mode its layout's guard.
    auto const fake = FakeHandler {};
    for (auto const engine:
         { ExecutionEngine::Reference, ExecutionEngine::Interpreter, ExecutionEngine::Compiled })
    {
        auto config = EngineConfig { .features = isoline::api::compiledFeatures(), .engine = engine };
        CHECK(Engine { config }.requiredGuardBytes() == 0);
    }
    auto const capped = publishedLayout(isoline::runtime::LayoutRow::Capped);
    CHECK(Engine { guardConfig(fake.handler, capped) }.requiredGuardBytes() == uint64_t { 32 } << 20);
    CHECK(Engine { guardConfig(fake.handler, WholePages) }.requiredGuardBytes() == WholePages.guardBytes);
}

TEST_CASE("Engine.memoryRequirementsPerMemory")
{
    // Under Wasmtime parity a memory32 of 64 KiB pages relies on the guard and, its checks elided, on
    // reservation + guard of reach; memory64 and custom pages stay explicit and need nothing. Capped checks
    // the index and needs the guard alone; explicit mode nothing at all.
    using isoline::binary::AddressType;
    using isoline::binary::MemoryType;
    using isoline::runtime::MemoryRequirements;
    auto const fake = FakeHandler {};
    constexpr auto Guard = uint64_t { 32 } << 20;
    auto const memory32 = MemoryType { .limits = { .min = 1, .max = 2 } };
    auto const memory64 = MemoryType { .limits = { .min = 1, .max = 2, .addressType = AddressType::I64 } };
    auto const bytePages = MemoryType { .limits = { .min = 1, .max = 2 }, .pageSizeLog2 = 0 };
    auto const parity =
        Engine { guardConfig(fake.handler, publishedLayout(isoline::runtime::LayoutRow::WasmtimeParity)) };
    CHECK(parity.memoryRequirements(memory32)
          == MemoryRequirements { .guardBytes = Guard, .reachBytes = (uint64_t { 4 } << 30) + Guard });
    CHECK(parity.memoryRequirements(memory64) == MemoryRequirements {});
    CHECK(parity.memoryRequirements(bytePages) == MemoryRequirements {});
    auto const capped =
        Engine { guardConfig(fake.handler, publishedLayout(isoline::runtime::LayoutRow::Capped)) };
    CHECK(capped.memoryRequirements(memory32) == MemoryRequirements { .guardBytes = Guard, .reachBytes = 0 });
    auto explicitConfig = guardConfig(nullptr);
    explicitConfig.guardPages = std::nullopt;
    CHECK(Engine { explicitConfig }.memoryRequirements(memory32) == MemoryRequirements {});
}

TEST_CASE("Engine.identityCoversBoundsAndLayout")
{
    // A module of guard-page code runs only in a store laid out as it relies on: explicit and guard engines
    // differ, as do two layouts differing in either field; the handler is no part of it.
    auto const fake = FakeHandler {};
    auto const identity = [](EngineConfig const& config) {
        return config.identity();
    };
    auto const guard = identity(guardConfig(fake.handler));
    auto explicitConfig = guardConfig(fake.handler);
    explicitConfig.guardPages = std::nullopt;
    CHECK(identity(explicitConfig) != guard);
    CHECK_FALSE(identity(explicitConfig).guardLayout.has_value());
    CHECK(guard.guardLayout == WholePages);
    auto wider = WholePages;
    wider.reservationBytes *= 2;
    CHECK(identity(guardConfig(fake.handler, wider)) != guard);
    auto longer = WholePages;
    longer.guardBytes *= 2;
    CHECK(identity(guardConfig(fake.handler, longer)) != guard);
    CHECK(identity(guardConfig(nullptr)) == guard);
}

TEST_CASE("Engine.defaultAllocatorMeetsTheRequirements")
{
    // The engine's default allocator: the heap's for explicit checks; reserved memories of the engine's
    // layout in guard mode, whose guard and reach meet memoryRequirements() for the memory's type.
    auto const fake = FakeHandler {};
    auto const type = isoline::binary::MemoryType { .limits = { .min = 1, .max = 4 } };
    auto const request = isoline::runtime::MemoryRequest { .type = type,
                                                           .initialBytes = uint64_t { 1 } << 16,
                                                           .maximumBytes = uint64_t { 4 } << 16 };
    auto explicitConfig = guardConfig(nullptr);
    explicitConfig.guardPages = std::nullopt;
    auto const heap = Engine { explicitConfig }.defaultMemoryAllocator();
    REQUIRE(heap != nullptr);
    CHECK(dynamic_cast<isoline::runtime::HeapMemoryAllocator const*>(heap.get()) != nullptr);
    auto const engine = Engine { guardConfig(fake.handler) };
    auto const reserved = engine.defaultMemoryAllocator();
    REQUIRE(reserved != nullptr);
    auto const memory = reserved->allocate(request);
    REQUIRE(memory.has_value());
    auto const needed = engine.memoryRequirements(type);
    CHECK(needed.guardBytes == WholePages.guardBytes);
    CHECK((*memory)->guardBytes() >= needed.guardBytes);
    CHECK((*memory)->bytes().size() + (*memory)->guardBytes() >= needed.reachBytes);
}

TEST_CASE("Engine.moduleOutlivesEngineAndHandler", "[guardpages]")
{
    // The embedder lets go of its engine and its handler; the module's registration still holds the handler,
    // so a fault of an instance of it is still a trap, and the handler goes only with the last module.
    isoline::execution::testing::requireGuardPageCode();
    auto handler = FaultHandler::install(FaultHandlerConfig {}, isoline::platform::systemFaultInterception());
    REQUIRE(handler.has_value());
    auto const observed = std::weak_ptr<FaultHandler> { *handler };
    auto engine =
        std::optional<Engine> { std::in_place,
                                runnableGuardConfig(std::move(*handler),
                                                    publishedLayout(isoline::runtime::LayoutRow::Capped)) };
    auto const token = engine->prepareThread();
    REQUIRE(token.has_value());
    auto const allocator = engine->defaultMemoryAllocator();
    auto store = isoline::api::Store::create(*engine, *allocator);
    REQUIRE(store.has_value());
    auto module = std::optional { engine->load(wasmOf(OneAccess)) };
    REQUIRE(module->has_value());
    auto const instance = (*store)->instantiate(**module, isoline::api::Imports {});
    REQUIRE(instance.has_value());
    engine.reset();
    REQUIRE_FALSE(observed.expired());
    // A load straddling the end: under Capped the index is in bounds, and the access faults in the guard.
    auto const faulted = callI32(*instance, "load", std::array { 65'534U });
    REQUIRE_FALSE(faulted.has_value());
    auto const* const trap = std::get_if<isoline::api::Trap>(&faulted.error().detail);
    REQUIRE(trap != nullptr);
    CHECK(trap->code == isoline::api::TrapCode::OutOfBoundsMemoryAccess);
    CHECK(callI32(*instance, "answer") == std::vector { 42U });
    module.reset();
    REQUIRE_FALSE(observed.expired()); // The instance's module instance holds the code.
    store->reset();
    CHECK(observed.expired());
    // Uninstalled with it: the next handler installs.
    CHECK(FaultHandler::install(FaultHandlerConfig {}, isoline::platform::systemFaultInterception())
              .has_value());
}

TEST_CASE("Precompiled.guardModeRegistersFaultSites", "[guardpages]")
{
    // A guard-mode object loads as a fresh load does: its code registered with the engine's handler before
    // the load returns, so that an out-of-bounds access faults into its trap.
    isoline::execution::testing::requireGuardPageCode();
    auto handler = FaultHandler::install(FaultHandlerConfig {}, isoline::platform::systemFaultInterception());
    REQUIRE(handler.has_value());
    auto const engine =
        Engine { runnableGuardConfig(*handler, publishedLayout(isoline::runtime::LayoutRow::Capped)) };
    auto const token = engine.prepareThread();
    REQUIRE(token.has_value());
    auto const bytes = wasmOf(OneAccess);
    auto payload = engine.precompile(bytes);
    REQUIRE(payload.has_value());
    auto const key = isoline::cache::MacKey::generate(core::systemRandom());
    auto const sealed = isoline::cache::sealObject(
        key,
        isoline::cache::ObjectContents {
            .source = isoline::cache::CoreModuleSource { .moduleHash = isoline::cache::hashModule(bytes) },
            .identity = engine.identity(),
            .moduleBytes = bytes,
            .payload = std::move(*payload) });
    auto const loaded = engine.loadPrecompiled(sealed, isoline::api::CallerModuleBytes {});
    REQUIRE(loaded.has_value());
    CHECK_FALSE(compiledOf(*loaded).compiled().faultSites.empty());
    CHECK(registers(**handler, *loaded));
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store::create(engine, *allocator);
    REQUIRE(store.has_value());
    auto const instance = (*store)->instantiate(*loaded, isoline::api::Imports {});
    REQUIRE(instance.has_value());
    // A load straddling the end: under Capped the index is in bounds, and the access faults in the guard.
    auto const faulted = callI32(*instance, "load", std::array { 65'534U });
    REQUIRE_FALSE(faulted.has_value());
    auto const* const trap = std::get_if<isoline::api::Trap>(&faulted.error().detail);
    REQUIRE(trap != nullptr);
    CHECK(trap->code == isoline::api::TrapCode::OutOfBoundsMemoryAccess);
    CHECK(callI32(*instance, "answer") == std::vector { 42U });
}

TEST_CASE("Engine.nestedInvocationRestoresTheFaultResume", "[guardpages][shadow-stack]")
{
    // A → host → B, B of another module, which traps deep; the host absorbs it and returns; A then faults in
    // the guard. B's entry recorded its own trampoline's return site as where a fault resumes
    // (ExecutionState::faultResume); the nested invocation's end puts A's back (CompiledExecutor), so A's
    // fault resumes at A's entry, a return the shadow stack still holds. Left at B's, the fault would resume
    // at a return site long popped: under enforced Windows CET, NtContinue's context-IP check refuses it
    // (windows-cfg-cet). Both trampolines' return sites run the same instructions, so where CET is not
    // enforced the fault cannot tell them apart: the host reads the resumption itself, before and after B.
    isoline::execution::testing::requireGuardPageCode();
    auto handler = FaultHandler::install(FaultHandlerConfig {}, isoline::platform::systemFaultInterception());
    REQUIRE(handler.has_value());
    auto const engine = Engine { runnableGuardConfig(std::move(*handler),
                                                     publishedLayout(isoline::runtime::LayoutRow::Capped)) };
    auto const token = engine.prepareThread();
    REQUIRE(token.has_value());
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store::create(engine, *allocator);
    REQUIRE(store.has_value());
    constexpr auto Inner = std::string_view { R"((module
  (func $deep (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (call $deep (i32.sub (local.get 0) (i32.const 1))))
      (else unreachable)))
  (func (export "b") (drop (call $deep (i32.const 100)))))
)" };
    constexpr auto Outer = std::string_view { R"((module
  (import "host" "nested" (func $nested))
  (memory 1)
  (func (export "a") (param i32) (result i32) (call $nested) (i32.load (local.get 0)))
  (func (export "answer") (result i32) (i32.const 42)))
)" };
    auto const inner = engine.load(wasmOf(Inner));
    REQUIRE(inner.has_value());
    auto const innerInstance = (*store)->instantiate(*inner, isoline::api::Imports {});
    REQUIRE(innerInstance.has_value());
    auto const b = functionOf(*innerInstance, "b");
    auto* const executor = dynamic_cast<isoline::execution::CompiledExecutor*>(
        &isoline::api::testing::RuntimeAccess::executorOf(**store));
    REQUIRE(executor != nullptr);
    auto& runtimeStore = isoline::api::testing::runtimeOf(**store);
    auto const faultResume = [&] {
        return isoline::execution::testing::ExecutorInternals::state(*executor, runtimeStore).faultResume;
    };
    auto nestedTraps = std::vector<std::optional<isoline::api::TrapCode>> {};
    // Per nested call, A's resumption as the host found it, and as B's invocation left it.
    auto resumes = std::vector<std::pair<std::uintptr_t, std::uintptr_t>> {};
    auto imports = isoline::api::Imports {};
    imports.define("host",
                   "nested",
                   isoline::binary::FuncType {},
                   isoline::api::makeHostFunction([&](isoline::api::HostContext& context,
                                                      std::span<isoline::api::Value const> /*arguments*/,
                                                      std::span<isoline::api::Value> /*results*/) noexcept
                                                      -> std::expected<void, isoline::runtime::Abrupt> {
                       auto const outerResume = faultResume();
                       auto const outcome = context.invoke(b.address(), {}, {});
                       resumes.emplace_back(outerResume, faultResume());
                       auto const* const trap =
                           outcome ? nullptr : std::get_if<isoline::runtime::Trap>(&outcome.error());
                       nestedTraps.push_back(trap != nullptr ? std::optional { trap->code } : std::nullopt);
                       return {};
                   }));
    auto const outer = engine.load(wasmOf(Outer));
    REQUIRE(outer.has_value());
    auto const outerInstance = (*store)->instantiate(*outer, imports);
    REQUIRE(outerInstance.has_value());
    for ([[maybe_unused]] auto const attempt: { 1, 2 })
    {
        // Under Capped the index is in bounds of the reservation, and a load straddling the end faults in the
        // guard.
        auto const faulted = callI32(*outerInstance, "a", std::array { 65'534U });
        REQUIRE_FALSE(faulted.has_value());
        auto const* const trap = std::get_if<isoline::api::Trap>(&faulted.error().detail);
        REQUIRE(trap != nullptr);
        CHECK(trap->code == isoline::api::TrapCode::OutOfBoundsMemoryAccess);
    }
    CHECK(nestedTraps
          == std::vector<std::optional<isoline::api::TrapCode>>(2, isoline::api::TrapCode::Unreachable));
    REQUIRE(resumes.size() == 2);
    for (auto const& [outerResume, afterInner]: resumes)
    {
        CHECK(outerResume != 0);
        CHECK(afterInner == outerResume);
    }
    CHECK(callI32(*outerInstance, "answer") == std::vector { 42U });
}

TEST_CASE("Engine.prepareAndReleaseOnManyThreads", "[threading]")
{
    // Eight small-stacked threads prepare (nested, twice each) and release their alternate signal stacks at
    // once: each thread ends as it began, and while all of them hold one, no two share an area.
    auto const fake = FakeHandler {};
    auto const engine = Engine { guardConfig(fake.handler) };
    constexpr auto ThreadCount = 8;
    auto failures = std::atomic<int> { 0 };
    auto prepared = std::atomic<int> { 0 };
    auto areasMutex = std::mutex {};
    auto areas = std::vector<isoline::platform::StackArea> {};
    auto threads = std::vector<std::thread> {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, ThreadCount))
        threads.emplace_back([&] {
            auto const ran =
                isoline::runtime::testing::runOnSmallStack(isoline::runtime::testing::SmallStackBytes, [&] {
                    auto const system = isoline::platform::makeSystemAlternateStack();
                    auto const before = system->query();
                    {
                        auto outer = std::optional { engine.prepareThread() };
                        auto const inner = engine.prepareThread();
                        if (!outer->has_value() || !inner.has_value())
                            ++failures;
                        auto const area = system->current();
                        {
                            auto const lock = std::scoped_lock { areasMutex };
                            areas.push_back(area.area);
                        }
                        // Every thread holds its stack until all have one, within a deadline.
                        ++prepared;
                        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { 30 };
                        while (prepared.load() < ThreadCount && std::chrono::steady_clock::now() < deadline)
                            std::this_thread::yield();
                        outer.reset();
                        if (system->current() != area)
                            ++failures;
                    }
                    if (system->query() != before)
                        ++failures;
                });
            if (!ran)
                ++failures;
        });
    for (auto& thread: threads)
        thread.join();
    CHECK(failures.load() == 0);
    CHECK(prepared.load() == ThreadCount);
    REQUIRE(areas.size() == std::size_t { ThreadCount });
    if (ThisPlatform.system != isoline::platform::OperatingSystem::Windows)
    {
        std::ranges::sort(areas, {}, &isoline::platform::StackArea::base);
        CHECK(std::ranges::adjacent_find(areas) == areas.end());
    }
}

TEST_CASE("Engine.sharedStackOutlivesItsEngine")
{
    // Engine A prepares a thread, engine B shares A's stack; A's token and A go. B's token still co-owns the
    // seams A's stack was made with, so releasing it takes the stack down through them, never through
    // freed ones.
    auto const fake = FakeHandler {};
    auto stacks = std::make_shared<FakeAlternateStack>();
    auto const observed = std::weak_ptr<FakeAlternateStack> { stacks };
    auto memory = std::make_shared<isoline::platform::SystemVirtualMemory>();
    auto const observedMemory = std::weak_ptr<isoline::platform::SystemVirtualMemory> { memory };
    auto engineA = std::optional<Engine> {};
    {
        auto config = guardConfig(fake.handler);
        config.alternateStack = std::move(stacks);
        config.virtualMemory = std::move(memory);
        engineA.emplace(std::move(config));
    }
    // On the heap: GCC 14 -O3 takes an optional of it for uninitialized when it is reset
    // (-Wmaybe-uninitialized).
    auto tokenA = std::make_unique<decltype(engineA->prepareThread())>(engineA->prepareThread());
    REQUIRE(tokenA->has_value());
    CHECK_FALSE((*tokenA)->empty());
    auto config = guardConfig(fake.handler);
    config.alternateStack = observed.lock();
    auto const engineB = Engine { config };
    config.alternateStack.reset();
    // On the heap: GCC 14 -O3 takes an optional of it for uninitialized when it is reset
    // (-Wmaybe-uninitialized).
    auto tokenB = std::make_unique<decltype(engineB.prepareThread())>(engineB.prepareThread());
    REQUIRE(tokenB->has_value());
    CHECK_FALSE((*tokenB)->empty());
    CHECK(observed.lock()->installs == 1);
    tokenA.reset();
    engineA.reset();
    CHECK_FALSE(observedMemory.expired());
    REQUIRE_FALSE(observed.expired());
    CHECK(observed.lock()->disables == 0);
    tokenB.reset();
    CHECK(observedMemory.expired());
    REQUIRE_FALSE(observed.expired()); // engine B's own
    CHECK(observed.lock()->disables == 1);
}

TEST_CASE("Engine.recreatedHandlerSharesTheLiveStack")
{
    // A token of a handler since destroyed still holds the thread's stack: a new handler's engine shares it,
    // rather than mistaking it for a foreign one, and it goes with the last token of either.
    auto const stacks = std::make_shared<FakeAlternateStack>();
    auto tokenOfTheFirst = std::optional<std::expected<isoline::api::ThreadPreparation, PrepareError>> {};
    {
        auto const first = FakeHandler {};
        auto config = guardConfig(first.handler);
        config.alternateStack = stacks;
        tokenOfTheFirst.emplace(Engine { config }.prepareThread());
    }
    REQUIRE(tokenOfTheFirst->has_value());
    auto const second = FakeHandler {};
    auto config = guardConfig(second.handler);
    config.alternateStack = stacks;
    auto tokenOfTheSecond = std::optional { Engine { config }.prepareThread() };
    REQUIRE(tokenOfTheSecond->has_value());
    CHECK_FALSE((*tokenOfTheSecond)->empty());
    CHECK(stacks->installs == 1);
    tokenOfTheFirst.reset();
    CHECK(stacks->disables == 0);
    CHECK(stacks->state == AlternateStackState::Installed);
    tokenOfTheSecond.reset();
    CHECK(stacks->disables == 1);
}

TEST_CASE("Engine.preparedThreadsTakeFaults", "[guardpages]")
{
    // Eight prepared threads each take a guest's fault in PinnedEntry, which the handler, running on the
    // thread's alternate signal stack where it has one, turns into a trap; then they release.
    if (ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("no code can be generated on this platform");
    auto handler = FaultHandler::install(FaultHandlerConfig { .maxCodeRegions = 4, .roles = pinnedRoles() },
                                         isoline::platform::systemFaultInterception());
    REQUIRE(handler.has_value());
    auto const code = isoline::platform::testing::SealedFaultingCode {};
    auto const sites = std::array<isoline::compiler::FaultSite, 1> { {
        { .codeOffset = static_cast<uint32_t>(code.pinnedFaultOffset()), .memory = 0 },
    } };
    auto const registration = (*handler)->registerCode(
        isoline::execution::CodeRegion { .begin = code.base(),
                                         .end = code.end(),
                                         .sites = sites,
                                         .layout = { .reservationBytes = 4'096, .guardBytes = 0 } });
    REQUIRE(registration.has_value());
    auto const engine = Engine { guardConfig(*handler) };
    auto traps = std::atomic<int> { 0 };
    auto threads = std::vector<std::thread> {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 8))
        threads.emplace_back([&] {
            auto const token = engine.prepareThread();
            if (!token)
                return;
            auto state = isoline::compiler::ExecutionState {};
            state.faultResume = code.landingAddress();
            auto memory = isoline::runtime::MemoryView { .base = code.page(), .bytes = 0 };
            auto const memories = std::array<isoline::runtime::MemoryView const*, 1> { &memory };
            auto instance = isoline::compiler::InstanceContext {};
            instance.memory0 = &memory;
            instance.memories = memories.data();
            auto frame = std::array<uint64_t, 2> {};
            if (code.pinnedEntry(code.page(), &state, &instance, &frame[1]) == -1
                && state.pending.kind == isoline::compiler::PendingKind::Trap)
                ++traps;
        });
    for (auto& thread: threads)
        thread.join();
    CHECK(traps.load() == 8);
}

/// Calls a guard-mode compiled guest whose host function, as a fiber migrating would, comes back on another
/// thread by @p stacks' account: the thread compiled code resumes on is @p stacks' in every other respect.
/// @return The call's results.
/// @pre The host runs guard-page code (requireGuardPageCode(), called by the test case itself: a SKIP thrown
///      inside a CHECK's expression is caught by the CHECK and reported as an unexpected exception).
[[nodiscard]] static auto resumeOnAnotherThread(std::shared_ptr<FakeAlternateStack> const& stacks)
{
    auto handler = FaultHandler::install(FaultHandlerConfig {}, isoline::platform::systemFaultInterception());
    REQUIRE(handler.has_value());
    auto config =
        runnableGuardConfig(std::move(*handler), publishedLayout(isoline::runtime::LayoutRow::Capped));
    config.alternateStack = stacks;
    auto const engine = Engine { config };
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store::create(engine, *allocator);
    REQUIRE(store.has_value());
    auto imports = isoline::api::Imports {};
    imports.define("host",
                   "moved",
                   isoline::binary::FuncType {},
                   isoline::api::makeHostFunction([&](isoline::api::HostContext& /*context*/,
                                                      std::span<isoline::api::Value const> /*arguments*/,
                                                      std::span<isoline::api::Value> /*results*/) noexcept
                                                      -> std::expected<void, isoline::runtime::Abrupt> {
                       ++stacks->thread;
                       return {};
                   }));
    auto const module = engine.load(wasmOf(R"((module
  (import "host" "moved" (func $moved))
  (func (export "a") (result i32) (call $moved) (i32.const 42)))
)"));
    REQUIRE(module.has_value());
    auto const instance = (*store)->instantiate(*module, imports);
    REQUIRE(instance.has_value());
    return callI32(*instance, "a");
}

TEST_CASE("Engine.compiledResumeOnAnotherThreadNeedsItPrepared", "[guardpages]")
{
    // Compiled code a host function returns to on another thread than it left asks whether that thread is
    // prepared (P12 reconciliation item 21); a prepared one, or a system needing none, resumes it.
    isoline::execution::testing::requireGuardPageCode();
    auto const stacks = std::make_shared<FakeAlternateStack>();
    SECTION("an alternate signal stack large enough")
    {
        stacks->state = isoline::platform::AlternateStackState::Installed;
        stacks->setting.area.bytes =
            isoline::execution::AlternateSignalStack::MinimumMultiple * stacks->minimum;
    }
    SECTION("a system that needs none")
    {
        stacks->state = isoline::platform::AlternateStackState::NotNeeded;
    }
    CHECK(isoline::execution::isThreadPrepared(*stacks));
    CHECK(resumeOnAnotherThread(stacks) == std::vector { 42U });
}

TEST_CASE("Engine.threadPreparedOnlyWithASignalFrame")
{
    // A thread is prepared with an alternate signal stack of MinimumMultiple signal frames, or where the
    // system needs none; not with none, nor with a smaller one (Rust's std's 8 KiB).
    auto stacks = FakeAlternateStack {};
    CHECK_FALSE(isoline::execution::isThreadPrepared(stacks));
    stacks.state = isoline::platform::AlternateStackState::Installed;
    stacks.setting.area.bytes =
        (isoline::execution::AlternateSignalStack::MinimumMultiple * stacks.minimum) - 1;
    CHECK_FALSE(isoline::execution::isThreadPrepared(stacks));
    stacks.setting.area.bytes += 1;
    CHECK(isoline::execution::isThreadPrepared(stacks));
    stacks.state = isoline::platform::AlternateStackState::NotNeeded;
    CHECK(isoline::execution::isThreadPrepared(stacks));
}

TEST_CASE("Contract.ExecutionContext.compiledResumeNeedsAPreparedThread", "[.contract]")
{
    // A fiber running compiled code resumed on a thread the embedder never prepared: a fault there would find
    // no alternate signal stack to run the handler on.
    isoline::execution::testing::requireGuardPageCode();
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = resumeOnAnotherThread(std::make_shared<FakeAlternateStack>());
    FAIL("SURVIVED: compiled code resumed on an unprepared thread");
}

TEST_CASE("Contract.Engine.guardPagesNeedTheCompiledEngine", "[.contract]")
{
    // The interpreters check every access: guard mode would be a configuration they silently ignore.
    isoline::runtime::testing::endAtContractViolation();
    auto const fake = FakeHandler {};
    auto config = guardConfig(fake.handler);
    config.engine = ExecutionEngine::Interpreter;
    config.features = isoline::api::FeatureSet::wasm3();
    std::ignore = Engine { config };
    FAIL("SURVIVED");
}

TEST_CASE("Contract.Engine.guardPagesNeedAFaultHandler", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = Engine { guardConfig(nullptr) };
    FAIL("SURVIVED");
}

TEST_CASE("Contract.Engine.guardMustBeAPageMultipleOfTheInjectedPageSize", "[.contract]")
{
    // The page size is the injected memory's: 16 KiB pages make a 4 KiB guard a partial page.
    isoline::runtime::testing::endAtContractViolation();
    auto const fake = FakeHandler {};
    auto config =
        guardConfig(fake.handler, { .reservationBytes = uint64_t { 1 } << 20, .guardBytes = 4'096 });
    config.virtualMemory = std::make_shared<PageSizedMemory>(uint64_t { 16 } << 10);
    std::ignore = Engine { config };
    FAIL("SURVIVED");
}

TEST_CASE("Contract.Engine.guardMustNotBeEmpty", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto const fake = FakeHandler {};
    std::ignore =
        Engine { guardConfig(fake.handler, { .reservationBytes = uint64_t { 1 } << 20, .guardBytes = 0 }) };
    FAIL("SURVIVED");
}

TEST_CASE("Contract.Engine.guardIsAtMostTwoGiB", "[.contract]")
{
    // A folded offset is a signed 32-bit displacement: a guard above 2 GiB would let one go negative.
    isoline::runtime::testing::endAtContractViolation();
    auto const fake = FakeHandler {};
    std::ignore = Engine { guardConfig(
        fake.handler,
        { .reservationBytes = uint64_t { 1 } << 20,
          .guardBytes = isoline::runtime::MaximumGuardBytes + (uint64_t { 1 } << 16) }) };
    FAIL("SURVIVED");
}

TEST_CASE("Contract.Engine.reservationIsWholePages", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto const fake = FakeHandler {};
    std::ignore = Engine { guardConfig(fake.handler,
                                       { .reservationBytes = 4'097, .guardBytes = uint64_t { 1 } << 16 }) };
    FAIL("SURVIVED");
}

TEST_CASE("Contract.Engine.faultHandlerReadsTheHostTargetsRegisters", "[.contract]")
{
    // The handler reads the guest's state from the registers its roles name: a handler built for other
    // registers would read a host register as the execution state at every fault of the engine's code.
    auto const* const target = isoline::compiler::machine::targetRowOf(isoline::HostArchitecture);
    if (target == nullptr)
        SKIP("no backend generates code for this host, so no code relies on the handler's roles");
    isoline::runtime::testing::endAtContractViolation();
    auto roles = target->registerRoles;
    std::swap(roles.executionState, roles.instanceContext);
    auto interception = FakeFaultInterception {};
    auto installed = FaultHandler::install(FaultHandlerConfig { .roles = roles }, interception);
    REQUIRE(installed.has_value());
    std::ignore = Engine { guardConfig(*installed) };
    FAIL("SURVIVED");
}
