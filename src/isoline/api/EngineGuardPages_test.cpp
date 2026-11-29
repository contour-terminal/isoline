// SPDX-License-Identifier: Apache-2.0
// Guard-page configuration and thread preparation (EngineConfig::guardPages, Engine::prepareThread()).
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
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/execution/AlternateSignalStack.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/FakeAlternateStack.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>
#include <isoline/platform/testing/FaultingCode.hpp>
#include <isoline/platform/testing/RecordingVirtualMemory.hpp>
#include <isoline/platform/testing/SealedFaultingCode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>

using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;
using isoline::api::GuardPageMode;
using isoline::api::PrepareError;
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

/// A fault handler on a fake interception: guard mode's configuration without a signal.
struct FakeHandler
{
    FakeFaultInterception interception {};
    std::shared_ptr<FaultHandler> handler = [this] {
        auto installed = FaultHandler::install(FaultHandlerConfig { .roles = pinnedRoles() }, interception);
        REQUIRE(installed.has_value());
        return std::move(*installed);
    }();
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

TEST_CASE("Engine.guardModeLoadsWithItsHandler")
{
    // A guard-mode engine hands its fault handler to the code it loads (CompiledModuleCode::create()); its
    // compile stays explicit until the api turns guard pages on (Task 17), so the module loads and registers
    // nothing.
    if (isoline::HostArchitecture != isoline::compiler::machine::Architecture::X64)
        SKIP("the compiled engine runs on x86-64 hosts");
    auto const fake = FakeHandler {};
    auto config = guardConfig(fake.handler);
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    auto const engine = Engine { config };
    auto const empty = std::to_array<std::byte>({ std::byte { 0x00 },
                                                  std::byte { 0x61 },
                                                  std::byte { 0x73 },
                                                  std::byte { 0x6D },
                                                  std::byte { 0x01 },
                                                  std::byte { 0x00 },
                                                  std::byte { 0x00 },
                                                  std::byte { 0x00 } });
    CHECK(engine.load(empty).has_value());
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
    auto tokenA = std::optional { engineA->prepareThread() };
    REQUIRE(tokenA->has_value());
    CHECK_FALSE((*tokenA)->empty());
    auto config = guardConfig(fake.handler);
    config.alternateStack = observed.lock();
    auto const engineB = Engine { config };
    config.alternateStack.reset();
    auto tokenB = std::optional { engineB.prepareThread() };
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
                                         .layout = { .reservationBytes = 4'096, .guardBytes = 0 },
                                         .trapExit = code.landingAddress() });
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
