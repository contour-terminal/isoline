// SPDX-License-Identifier: Apache-2.0
//
// The api across threads: a module shared by stores on many threads at once, one store moving
// between threads, and a watchdog that interrupts a store from another thread and outlives it; and shared
// memories (the threads proposal, plan D3–D8): one memory between stores on threads of their own, made by
// the host or exported by a guest, the host's notify waking guests' waits, and the store's wait policy.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <future>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <thread>
#include <tuple>
#include <variant>
#include <vector>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/Contract.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::Feature;
using isoline::FeatureSet;
using isoline::api::CallError;
using isoline::api::CallFailure;
using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;
using isoline::api::Extern;
using isoline::api::ForeignImport;
using isoline::api::HeapMemoryAllocator;
using isoline::api::I32;
using isoline::api::I64;
using isoline::api::Imports;
using isoline::api::Instance;
using isoline::api::InstantiateError;
using isoline::api::InterruptState;
using isoline::api::InvalidSharedMemory;
using isoline::api::IPollObserver;
using isoline::api::Limit;
using isoline::api::Linkage;
using isoline::api::LinkError;
using isoline::api::LinkErrorCode;
using isoline::api::MemoryAccessError;
using isoline::api::MemoryType;
using isoline::api::Module;
using isoline::api::ObserverPollsMissing;
using isoline::api::PollSite;
using isoline::api::Refusal;
using isoline::api::SharedMemory;
using isoline::api::SharedMemoryOptions;
using isoline::api::Sharing;
using isoline::api::Store;
using isoline::api::StoreLimits;
using isoline::api::StoreOptions;
using isoline::api::SystemWaitEnvironment;
using isoline::api::Trap;
using isoline::api::TrapCode;
using isoline::api::Value;
using isoline::api::WaitPolicy;
using isoline::api::testing::engineRows;
using isoline::api::testing::contract::addModule;
using isoline::api::testing::contract::callI32;
using isoline::api::testing::contract::configOf;
using isoline::api::testing::contract::ContractLimits;
using isoline::api::testing::contract::functionOf;
using isoline::api::testing::contract::GateOutcome;
using isoline::api::testing::contract::Handover;
using isoline::api::testing::contract::HandoverInterrupt;
using isoline::api::testing::contract::HostAnswer;
using isoline::api::testing::contract::instanceModule;
using isoline::api::testing::contract::JoiningThread;
using isoline::api::testing::contract::onPreparedThread;
using isoline::api::testing::contract::Runtime;
using isoline::api::testing::contract::SpinBackstopSteps;
using isoline::api::testing::contract::StartGate;
using isoline::api::testing::contract::ThreadDeadline;
using isoline::api::testing::contract::Worker;

TEST_CASE("Threads.instantiatesConcurrently", "[threading]")
{
    auto const row = GENERATE(from_range(engineRows()));
    // One Module, shared by 8 threads, each with a store of its own: every round instantiates it and
    // calls add(1, 2).
    constexpr auto ThreadCount = 8;
    constexpr auto Rounds = 1'000;
    auto const engine = Engine { configOf(ContractLimits {}, row) };
    auto const loaded = engine.load(addModule().build());
    REQUIRE(loaded.has_value());
    auto const& module = *loaded;
    auto const imports = Imports {};
    auto gate = StartGate { ThreadCount };
    /// What one thread saw: how its start went, and each round's sum.
    struct Outcomes
    {
        GateOutcome gate = GateOutcome::TimedOut;
        std::vector<std::optional<Value>> sums;
    };
    auto const instantiateMany = [&] {
        auto outcomes = Outcomes {};
        auto const preparation = engine.prepareThread();
        auto allocator = HeapMemoryAllocator {};
        auto store = Store { engine, allocator };
        outcomes.gate = gate.arriveAndWait();
        if (!preparation.has_value())
            return outcomes;
        for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
        {
            auto const instance = store.instantiate(module, imports);
            auto const add = instance.has_value() ? instance->function("add") : std::nullopt;
            auto const args = std::array<Value, 2> { I32 { 1 }, I32 { 2 } };
            auto results = std::array<Value, 1> {};
            auto const called = add.has_value() && instance->call(*add, args, results).has_value();
            outcomes.sums.push_back(called ? std::optional { results[0] } : std::nullopt);
        }
        return outcomes;
    };
    // Threads of their own (Worker), so that all of them reach the gate however few cores there are.
    auto workers = std::deque<Worker<Outcomes>> {};
    for ([[maybe_unused]] auto const thread: std::views::iota(0, ThreadCount))
        workers.emplace_back(instantiateMany);
    auto gates = std::vector<GateOutcome> {};
    auto sums = std::vector<std::optional<Value>> {};
    for (auto& worker: workers)
    {
        auto outcomes = worker.result("an instantiating thread");
        gates.push_back(outcomes.gate);
        std::ranges::move(outcomes.sums, std::back_inserter(sums));
    }
    CHECK(std::ranges::all_of(gates,
                              [](GateOutcome gateOutcome) { return gateOutcome == GateOutcome::Opened; }));
    CHECK(sums.size() == std::size_t { ThreadCount } * Rounds);
    CHECK(std::ranges::all_of(sums, [](auto const& sum) { return sum == Value { I32 { 3 } }; }));
}

TEST_CASE("Threads.instanceMovesBetweenThreads", "[threading]")
{
    auto const row = GENERATE(from_range(engineRows()));
    // Loaded on thread A, its store made and the module instantiated on B, called on C, one after the
    // other, and the store destroyed on the test thread: no state is the thread's own.
    auto const engine = Engine { configOf(ContractLimits {}, row) };
    auto allocator = HeapMemoryAllocator {};
    auto const loaded = onPreparedThread(engine, [&] { return engine.load(addModule().build()); });
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->has_value());
    auto store = std::unique_ptr<Store> {};
    auto const created = onPreparedThread(engine, [&] {
        store = std::make_unique<Store>(engine, allocator);
        return store->instantiate(**loaded, Imports {});
    });
    REQUIRE(created.has_value());
    REQUIRE(created->has_value());
    auto const instance = **created;
    auto const add = functionOf(instance, "add");
    auto const sum = onPreparedThread(engine, [&] { return callI32(instance, add, std::array { 1U, 2U }); });
    REQUIRE(sum.has_value());
    CHECK(*sum == std::vector { 3U });
    store.reset();
}

TEST_CASE("Threads.watchdogInterruptsASpinningCall", "[threading]")
{
    auto const row = GENERATE(from_range(engineRows()));
    // A watchdog thread interrupts the spinning call (at a fixed back-edge, where the call waits for it:
    // see HandoverInterrupt), and keeps the store's interrupter past the store:
    // interrupting it then is harmless, and it still reads Interrupted.
    auto handover = HandoverInterrupt {};
    auto handedOver = Handover::TimedOut;
    auto afterStoreGone = std::optional<InterruptState> {};
    auto spun = std::optional<std::expected<std::vector<uint32_t>, CallError>> {};
    auto watchdog = std::optional<JoiningThread> {};
    // After the watchdog: on any way out it is destroyed first, which wakes the watchdog as a broken
    // promise before the watchdog is joined.
    auto storeGone = std::promise<void> {};
    {
        auto runtime = Runtime {
            configOf(ContractLimits {}, row, SpinBackstopSteps), nullptr, HostAnswer::Return, &handover
        };
        auto const instance = runtime.instantiate(runtime.load(instanceModule()));
        watchdog.emplace([&handover,
                          &handedOver,
                          &afterStoreGone,
                          interrupter = runtime.store().interrupter(),
                          gone = storeGone.get_future()] {
            handedOver = handover.interruptAtHandover(*interrupter);
            if (gone.wait_for(ThreadDeadline) != std::future_status::ready)
                return;
            interrupter->interrupt();
            afterStoreGone = interrupter->state();
        });
        spun = callI32(instance, "spin");
        handover.finish();
    }
    storeGone.set_value();
    watchdog.reset();
    CHECK(handedOver == Handover::Interrupted);
    REQUIRE(spun.has_value());
    REQUIRE_FALSE(spun->has_value());
    CHECK(spun->error().failure() == CallFailure::Interrupted);
    CHECK(afterStoreGone == InterruptState::Interrupted);
}

namespace
{

/// How long a test waits for a guest's thread before it fails.
constexpr auto WaitDeadline = std::chrono::seconds { 60 };

/// The reference engine with the threads proposal: the one that runs shared memories and atomics.
[[nodiscard]] Engine threadsEngine()
{
    return Engine { EngineConfig { .features = FeatureSet::wasm3().with(Feature::Threads),
                                   .engine = ExecutionEngine::Reference } };
}

/// The module @p text in the text format, loaded by @p engine.
[[nodiscard]] Module loadText(Engine const& engine, std::string_view text)
{
    auto const bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto loaded = engine.load(*bytes);
    REQUIRE(loaded.has_value());
    return *loaded;
}

/// A shared memory of @p pages pages at least and most, made by the host for @p engine.
[[nodiscard]] SharedMemory sharedMemoryOf(Engine const& engine, uint64_t pages = 1)
{
    auto created = SharedMemory::create(
        engine, MemoryType { .limits = { .min = pages, .max = pages }, .sharing = Sharing::Shared });
    REQUIRE(created.has_value());
    return std::move(*created);
}

/// Imports binding @p memory as env.mem.
[[nodiscard]] Imports importsOf(SharedMemory const& memory)
{
    auto imports = Imports {};
    imports.define("env", "mem", memory);
    return imports;
}

/// A guest that waits on env.mem (wait, as memory.atomic.wait32 of address, expected and timeout) and counts
/// on it (count, n atomic increments of the word at 0).
constexpr auto WaitingGuest = std::string_view { R"((module (import "env" "mem" (memory 1 1 shared))
    (func (export "wait") (param i32 i32 i64) (result i32)
        (memory.atomic.wait32 (local.get 0) (local.get 1) (local.get 2)))
    (func (export "count") (param i32)
        (loop $more
            (drop (i32.atomic.rmw.add (i32.const 0) (i32.const 1)))
            (local.set 0 (i32.sub (local.get 0) (i32.const 1)))
            (br_if $more (local.get 0))))))" };

/// What a guest's wait returned (0 woken, 1 not-equal, 2 timed out), or the trap it ended with.
using WaitResult = std::variant<uint32_t, TrapCode>;

/// Calls @p instance's wait at @p address for @p expected, waiting @p timeout nanoseconds (forever when
/// negative). It asserts nothing, so a worker's body may call it: the test thread checks what it returned.
/// @return What the wait returned or trapped with; nullopt when it has no wait, or the call failed otherwise.
[[nodiscard]] std::optional<WaitResult> waitOn(Instance const& instance,
                                               uint32_t address,
                                               uint32_t expected,
                                               int64_t timeout)
{
    auto const wait = instance.function("wait");
    if (!wait)
        return std::nullopt;
    auto const args =
        std::array<Value, 3> { I32 { address }, I32 { expected }, I64 { static_cast<uint64_t>(timeout) } };
    auto results = std::array<Value, 1> {};
    auto const called = instance.call(*wait, args, results);
    if (!called)
    {
        auto const* trap = std::get_if<Trap>(&called.error().detail);
        if (trap == nullptr)
            return std::nullopt;
        return WaitResult { trap->code };
    }
    return WaitResult { std::get<I32>(results[0]).bits };
}

/// Whether this host has the futex row, which a store's own wait environment parks on.
[[nodiscard]] bool hostParksOnTheFutex()
{
    auto const factories = isoline::runtime::hostParkWakeFactories();
    return std::ranges::find(
               factories, isoline::runtime::ParkWake::Futex, &isoline::runtime::ParkWakeFactory::wake)
           != factories.end();
}

/// Spins until @p memory has @p count waiters, or the deadline passes.
/// @return Whether it has them.
[[nodiscard]] bool awaitWaiters(SharedMemory const& memory, uint32_t count)
{
    auto const deadline = std::chrono::steady_clock::now() + WaitDeadline;
    while (isoline::api::testing::RuntimeAccess::linearMemoryOf(memory)->waiters().waiters() < count)
    {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        std::this_thread::yield();
    }
    return true;
}

/// Interrupts a store when it goes out of scope: declared after the Worker running the store's guest, it ends
/// a guest still waiting before the Worker joins it, so a failed REQUIRE ends the case instead of hanging it.
class InterruptOnExit
{
  public:
    /// @param interrupter The store's interrupter.
    explicit InterruptOnExit(std::shared_ptr<isoline::api::Interrupter> interrupter) noexcept:
        _interrupter { std::move(interrupter) }
    {
    }
    InterruptOnExit(InterruptOnExit const&) = delete;
    InterruptOnExit(InterruptOnExit&&) = delete;
    InterruptOnExit& operator=(InterruptOnExit const&) = delete;
    InterruptOnExit& operator=(InterruptOnExit&&) = delete;
    ~InterruptOnExit() { _interrupter->interrupt(); }

  private:
    std::shared_ptr<isoline::api::Interrupter> _interrupter;
};

/// A wait environment that parks on a ConditionWaiter of its own and counts the records unparked through it:
/// which store's waiter a notify woke a record through.
class CountingWaitEnvironment final: public isoline::runtime::IWaitEnvironment
{
  public:
    [[nodiscard]] isoline::runtime::IAtomicWaiter& waiter() noexcept override { return _waiter; }
    [[nodiscard]] isoline::runtime::IMonotonicClock const& clock() const noexcept override
    {
        return isoline::runtime::steadyClock();
    }
    [[nodiscard]] std::shared_ptr<isoline::api::IInterruptWake> interruptWake() const noexcept override
    {
        return nullptr;
    }

    /// How many records were unparked through its waiter.
    [[nodiscard]] uint32_t unparked() const noexcept { return _waiter.unparked.load(); }

  private:
    /// The ConditionWaiter, counting its unparks.
    class Waiter final: public isoline::runtime::IAtomicWaiter
    {
      public:
        void park(isoline::runtime::WaitRecord& record,
                  isoline::runtime::ParkDeadline const& deadline,
                  isoline::api::Interrupter const& interrupter) noexcept override
        {
            _inner.park(record, deadline, interrupter);
        }
        void unpark(isoline::runtime::WaitRecord& record) noexcept override
        {
            unparked.fetch_add(1);
            _inner.unpark(record);
        }

        std::atomic<uint32_t> unparked = 0; ///< The records unparked.

      private:
        isoline::runtime::ConditionWaiter _inner { isoline::runtime::steadyClock(),
                                                   isoline::runtime::DefaultWaitInterruptSlice };
    };

    Waiter _waiter;
};

} // namespace

TEST_CASE("Threads.sharedMemoryAcrossStores", "[threading][atomics]")
{
    // One memory the host made, imported by four stores on four threads of their own: each guest adds 1 to
    // the word at 0 a hundred thousand times, atomically, so the host reads every increment once.
    constexpr auto ThreadCount = 4;
    constexpr auto Increments = 100'000;
    auto const engine = threadsEngine();
    auto const module = loadText(engine, WaitingGuest);
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    auto gate = StartGate { ThreadCount };
    auto const countMany = [&] {
        auto const preparation = engine.prepareThread();
        auto allocator = HeapMemoryAllocator {};
        auto store = Store { engine, allocator };
        auto const instance = store.instantiate(module, imports);
        auto const opened = gate.arriveAndWait();
        if (!preparation.has_value() || !instance.has_value() || opened != GateOutcome::Opened)
            return false;
        auto const count = instance->function("count");
        auto const args = std::array<Value, 1> { I32 { Increments } };
        return count.has_value() && instance->call(*count, args, std::span<Value> {}).has_value();
    };
    auto workers = std::deque<Worker<bool>> {};
    for ([[maybe_unused]] auto const thread: std::views::iota(0, ThreadCount))
        workers.emplace_back(countMany);
    for (auto& worker: workers)
        CHECK(worker.result("a counting store"));
    CHECK(memory.atomicLoad<uint32_t>(0) == uint32_t { ThreadCount * Increments });
}

TEST_CASE("Threads.exportedSharedMemoryImportedElsewhere", "[atomics]")
{
    // A guest's own shared memory, exported, is the memory itself: another store imports it, both see each
    // other's writes and grows, and it outlives the store that made it.
    auto const engine = threadsEngine();
    auto allocator = HeapMemoryAllocator {};
    auto creator = std::make_unique<Store>(engine, allocator);
    auto const owner = creator->instantiate(loadText(engine, R"((module (memory (export "m") 1 2 shared)
            (func (export "put") (param i32) (i32.atomic.store (i32.const 8) (local.get 0)))))"),
                                            Imports {});
    REQUIRE(owner.has_value());
    auto const exported = owner->memory("m");
    REQUIRE(exported.has_value());
    CHECK(exported->sharing() == Sharing::Shared);
    auto shared = owner->sharedMemory("m");
    REQUIRE(shared.has_value());
    CHECK_FALSE(owner->sharedMemory("put").has_value());

    auto importer = Store { engine, allocator };
    auto imports = Imports {};
    imports.define("env", "m", *shared);
    auto const user = importer.instantiate(loadText(engine, R"((module (import "env" "m" (memory 1 2 shared))
            (func (export "get") (result i32) (i32.atomic.load (i32.const 8)))
            (func (export "size") (result i32) (memory.size))))"),
                                           imports);
    REQUIRE(user.has_value());
    auto const put = owner->function("put");
    REQUIRE(put.has_value());
    REQUIRE(owner->call(*put, std::array<Value, 1> { I32 { 42 } }, std::span<Value> {}).has_value());
    auto const get = callI32(*user, "get");
    REQUIRE(get.has_value());
    CHECK(*get == std::vector { 42U });

    REQUIRE(shared->grow(1) == uint64_t { 1 });
    creator.reset();
    CHECK(callI32(*user, "size") == std::vector { 2U });
    CHECK(shared->atomicLoad<uint32_t>(8) == 42U);
}

TEST_CASE("Threads.hostNotifyWakesGuestWait", "[threading][atomics]")
{
    // A guest parked in memory.atomic.wait32 on a memory the host made is woken by the host's notify, which
    // counts it; a notify elsewhere wakes nothing.
    auto const engine = threadsEngine();
    auto memory = sharedMemoryOf(engine);
    auto const module = loadText(engine, WaitingGuest);
    auto const imports = importsOf(memory);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    auto const instance = store.instantiate(module, imports);
    REQUIRE(instance.has_value());
    auto waiting = Worker { [&] { return waitOn(*instance, 16, 0, -1); } };
    auto const unblock = InterruptOnExit { store.interrupter() };
    REQUIRE(awaitWaiters(memory, 1));
    CHECK(memory.notify(20, 1) == 0U);
    CHECK(memory.notify(16, 1) == 1U);
    CHECK(waiting.result("a waiting guest") == WaitResult { 0U });
}

TEST_CASE("Threads.hostNotifyReachesEachRecordsWaiter", "[threading][atomics]")
{
    // Guests of two stores, each parking through a wait environment of its own, wait on one address: one host
    // notify wakes both, each through the waiter of the store that parked it.
    auto const engine = threadsEngine();
    auto memory = sharedMemoryOf(engine);
    auto const module = loadText(engine, WaitingGuest);
    auto const imports = importsOf(memory);
    auto environments = std::array<CountingWaitEnvironment, 2> {};
    auto allocator = HeapMemoryAllocator {};
    auto const storeIn = [&](CountingWaitEnvironment& environment) {
        auto options = StoreOptions {};
        options.waitEnvironment = &environment;
        return Store { engine, allocator, options };
    };
    auto firstStore = storeIn(environments[0]);
    auto secondStore = storeIn(environments[1]);
    auto const firstInstance = firstStore.instantiate(module, imports);
    REQUIRE(firstInstance.has_value());
    auto const secondInstance = secondStore.instantiate(module, imports);
    REQUIRE(secondInstance.has_value());
    auto first = Worker { [&] { return waitOn(*firstInstance, 0, 0, -1); } };
    auto const unblockFirst = InterruptOnExit { firstStore.interrupter() };
    auto second = Worker { [&] { return waitOn(*secondInstance, 0, 0, -1); } };
    auto const unblockSecond = InterruptOnExit { secondStore.interrupter() };
    REQUIRE(awaitWaiters(memory, 2));
    CHECK(memory.notify(0, 2) == 2U);
    CHECK(first.result("the first store's guest") == WaitResult { 0U });
    CHECK(second.result("the second store's guest") == WaitResult { 0U });
    CHECK(environments[0].unparked() == 1U);
    CHECK(environments[1].unparked() == 1U);
}

TEST_CASE("Threads.unsharedMemoryFromOtherStoreIsForeignImport", "[atomics]")
{
    // An unshared memory is bound to its store (D3's premise, which lowers atomics on it as plain accesses):
    // another store's import of it is refused, and it has no shared form.
    auto const engine = threadsEngine();
    auto allocator = HeapMemoryAllocator {};
    auto owner = Store { engine, allocator };
    auto const instance =
        owner.instantiate(loadText(engine, R"((module (memory (export "m") 1)))"), Imports {});
    REQUIRE(instance.has_value());
    auto const memory = instance->memory("m");
    REQUIRE(memory.has_value());
    CHECK(memory->sharing() == Sharing::Unshared);
    CHECK_FALSE(instance->sharedMemory("m").has_value());
    auto imports = Imports {};
    imports.define("env", "m", Extern { *memory });
    auto other = Store { engine, allocator };
    auto const linked =
        other.instantiate(loadText(engine, R"((module (import "env" "m" (memory 1))))"), imports);
    REQUIRE_FALSE(linked.has_value());
    CHECK(linked.error() == InstantiateError { ForeignImport { .index = 0 } });
}

TEST_CASE("SharedMemory.effectiveMaximumIsReported", "[atomics]")
{
    // A maximum past SharedMemoryOptions::maxBytes is clamped to it, not refused (D4): the clamp is reported,
    // a grow within it succeeds and one past it is refused as the budget's.
    auto const engine = threadsEngine();
    constexpr auto PageBytes = uint64_t { 1 } << 16;
    auto memory =
        SharedMemory::create(engine,
                             MemoryType { .limits = { .min = 1, .max = 65'536 }, .sharing = Sharing::Shared },
                             SharedMemoryOptions { .maxBytes = 4 * PageBytes });
    REQUIRE(memory.has_value());
    CHECK(memory->effectiveMaximumPages() == 4U);
    CHECK(memory->type().limits.max == uint64_t { 65'536 });
    CHECK(memory->sizeBytes() == PageBytes);
    CHECK(memory->grow(3) == uint64_t { 1 });
    CHECK(memory->grow(1) == std::unexpected { isoline::api::MemoryGrowthError { Refusal::Limit } });
    CHECK(memory->sizeBytes() == 4 * PageBytes);
}

TEST_CASE("SharedMemory.createRefusesWhatCannotBeShared", "[atomics]")
{
    // What create() refuses, each before a byte is reserved: an engine without threads, a type that is not
    // shared, has no maximum or an unadmitted page size, and a minimum past the bytes it may reach.
    auto const shared = MemoryType { .limits = { .min = 1, .max = 1 }, .sharing = Sharing::Shared };
    auto const refusal =
        [](Engine const& engine, MemoryType const& type, SharedMemoryOptions const& options = {}) {
            auto const created = SharedMemory::create(engine, type, options);
            REQUIRE_FALSE(created.has_value());
            return created.error();
        };
    using isoline::api::SharedMemoryError;
    CHECK(refusal(Engine { EngineConfig { .engine = ExecutionEngine::Reference } }, shared)
          == SharedMemoryError { InvalidSharedMemory::ThreadsDisabled });
    auto const engine = threadsEngine();
    auto unshared = shared;
    unshared.sharing = Sharing::Unshared;
    CHECK(refusal(engine, unshared) == SharedMemoryError { InvalidSharedMemory::Unshared });
    auto unbounded = shared;
    unbounded.limits.max.reset();
    CHECK(refusal(engine, unbounded) == SharedMemoryError { InvalidSharedMemory::NoMaximum });
    auto oddPages = shared;
    oddPages.pageSizeLog2 = 3;
    CHECK(refusal(engine, oddPages) == SharedMemoryError { InvalidSharedMemory::PageSize });
    auto twoPages = shared;
    twoPages.limits = { .min = 2, .max = 2 };
    CHECK(refusal(engine, twoPages, SharedMemoryOptions { .maxBytes = uint64_t { 1 } << 16 })
          == SharedMemoryError { isoline::api::AllocationFailure { .kind = isoline::api::ExternKind::Memory,
                                                                   .reason = Refusal::Limit } });
}

TEST_CASE("SharedMemory.unalignedAtomicLoadRefused", "[atomics]")
{
    // An atomic access off its width's alignment is refused before its bounds, as the guest's atomic traps
    // (AtomicTrapOrderTable); an aligned one past the end is out of bounds. Plain reads and writes need no
    // alignment.
    auto const engine = threadsEngine();
    auto memory = sharedMemoryOf(engine);
    constexpr auto End = uint64_t { 1 } << 16;
    CHECK(memory.atomicLoad<uint32_t>(2) == std::unexpected { MemoryAccessError::Unaligned });
    CHECK(memory.atomicLoad<uint32_t>(End - 2) == std::unexpected { MemoryAccessError::Unaligned });
    CHECK(memory.atomicLoad<uint32_t>(End) == std::unexpected { MemoryAccessError::OutOfBounds });
    CHECK(memory.atomicStore<uint16_t>(1, uint16_t { 7 })
          == std::unexpected { MemoryAccessError::Unaligned });
    CHECK(memory.notify(6, 1) == std::unexpected { MemoryAccessError::Unaligned });
    CHECK(memory.notify(End, 1) == std::unexpected { MemoryAccessError::OutOfBounds });

    REQUIRE(memory.atomicStore<uint64_t>(8, uint64_t { 0x0102'0304'0506'0708 }).has_value());
    CHECK(memory.atomicLoad<uint64_t>(8) == uint64_t { 0x0102'0304'0506'0708 });
    CHECK(memory.atomicLoad<uint8_t>(8) == uint8_t { 0x08 });
    CHECK(memory.atomicLoad<uint16_t>(14) == uint16_t { 0x0102 });
    auto bytes = std::array<std::byte, 3> {};
    REQUIRE(memory.read(9, bytes).has_value());
    CHECK(bytes == std::array { std::byte { 0x07 }, std::byte { 0x06 }, std::byte { 0x05 } });
    REQUIRE(memory.write(End - 3, bytes).has_value());
    CHECK(memory.write(End - 2, bytes) == std::unexpected { MemoryAccessError::OutOfBounds });
    CHECK(memory.read(End - 2, bytes) == std::unexpected { MemoryAccessError::OutOfBounds });
    // No byte at any offset is no byte outside, as for Store::memoryRange().
    for (auto const offset: { End, End + 1, std::numeric_limits<uint64_t>::max() })
    {
        CHECK(memory.read(offset, std::span<std::byte> {}).has_value());
        CHECK(memory.write(offset, std::span<std::byte const> {}).has_value());
    }
}

TEST_CASE("Store.memoryRangeRefusesShared", "[atomics]")
{
    // A shared memory's bytes are no span (D5): every view of the store refuses it, its size and type are
    // still read, and the instance's shared handle reaches its bytes.
    auto const engine = threadsEngine();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    auto const instance = store.instantiate(
        loadText(engine, R"((module (memory (export "m") 1 1 shared) (data (i32.const 4) "\2a")))"),
        Imports {});
    REQUIRE(instance.has_value());
    auto const memory = instance->memory("m");
    REQUIRE(memory.has_value());
    REQUIRE(memory->sharing() == Sharing::Shared);
    CHECK(store.memoryRange(*memory, 0, 4) == std::unexpected { MemoryAccessError::Shared });
    CHECK(std::as_const(store).memoryRange(*memory, 0, 4) == std::unexpected { MemoryAccessError::Shared });
    CHECK(store.memoryView(*memory) == std::unexpected { MemoryAccessError::Shared });
    CHECK_FALSE(store.memoryBytes(*memory).has_value());
    CHECK(instance->memoryRange(*memory, 0, 4) == std::unexpected { MemoryAccessError::Shared });
    CHECK(store.memorySize(*memory).transform([](auto const& size) { return size.pages; }) == uint64_t { 1 });
    CHECK(store.memoryType(*memory).transform([](MemoryType const& type) { return type.sharing; })
          == Sharing::Shared);
    CHECK(instance->sharedMemory("m")->atomicLoad<uint8_t>(4) == uint8_t { 42 });
}

TEST_CASE("Store.blockPolicyDefault", "[atomics]")
{
    // A store such as this one waits by blocking its thread unless told to trap (D8): Block is the default,
    // and Suspend is a component store's, which has fibers to suspend. A wait of timeout 0 reaches the
    // comparison under Block and traps before it under Trap.
    STATIC_CHECK(StoreOptions {}.waitPolicy == WaitPolicy::Block);
    STATIC_CHECK(isoline::runtime::LastWaitPolicy == WaitPolicy::Suspend);
    CHECK(EngineConfig {}.waitInterruptSlice == isoline::api::DefaultWaitInterruptSlice);
    auto const engine = threadsEngine();
    auto memory = sharedMemoryOf(engine);
    auto const module = loadText(engine, WaitingGuest);
    auto const imports = importsOf(memory);
    auto allocator = HeapMemoryAllocator {};
    auto blocking = Store { engine, allocator };
    auto const blocked = blocking.instantiate(module, imports);
    REQUIRE(blocked.has_value());
    CHECK(waitOn(*blocked, 0, 0, 0) == WaitResult { 2U });
    CHECK(waitOn(*blocked, 0, 1, 0) == WaitResult { 1U });
    auto trappingOptions = StoreOptions {};
    trappingOptions.waitPolicy = WaitPolicy::Trap;
    auto trapping = Store { engine, allocator, trappingOptions };
    auto const trapped = trapping.instantiate(module, imports);
    REQUIRE(trapped.has_value());
    CHECK(waitOn(*trapped, 0, 0, 0) == WaitResult { TrapCode::WaitNotAllowed });
}

namespace
{

/// The process's environment, claiming to park fibers: what only a component store's may
/// (WaitPolicy::Suspend).
class FiberClaimingEnvironment final: public isoline::runtime::IWaitEnvironment
{
  public:
    [[nodiscard]] isoline::runtime::ParkTarget parkTarget() const noexcept override
    {
        return isoline::runtime::ParkTarget::Fiber;
    }
    [[nodiscard]] isoline::runtime::IAtomicWaiter& waiter() noexcept override
    {
        return isoline::runtime::systemWaitEnvironment().waiter();
    }
    [[nodiscard]] isoline::runtime::IMonotonicClock const& clock() const noexcept override
    {
        return isoline::runtime::systemWaitEnvironment().clock();
    }
    [[nodiscard]] std::shared_ptr<isoline::runtime::IInterruptWake> interruptWake() const noexcept override
    {
        return nullptr;
    }
};

} // namespace

// The contract tests below end the process at a failed Require, so they are hidden from the unit run:
// tests/CMakeLists.txt runs each in a process of its own and expects the Require's text.

TEST_CASE("Contract.Store.suspendNeedsAFiberWaiter", "[.contract]")
{
    // A store of its options alone has no fiber to suspend (D8): Suspend needs a fiber-parking environment.
    isoline::runtime::testing::endAtContractViolation();
    auto const engine = threadsEngine();
    auto allocator = HeapMemoryAllocator {};
    auto options = StoreOptions {};
    options.waitPolicy = WaitPolicy::Suspend;
    std::ignore = Store { engine, allocator, options };
    FAIL("SURVIVED: a store suspending waits with no fiber to suspend was made");
}

TEST_CASE("Contract.Store.aFiberWaiterNeedsSuspend", "[.contract]")
{
    // A waiter that suspends fibers never parks a thread: it comes with Suspend only.
    isoline::runtime::testing::endAtContractViolation();
    auto const engine = threadsEngine();
    auto allocator = HeapMemoryAllocator {};
    auto environment = FiberClaimingEnvironment {};
    auto options = StoreOptions {};
    options.waitEnvironment = &environment;
    std::ignore = Store { engine, allocator, options };
    FAIL("SURVIVED: a blocking store parking through a fiber waiter was made");
}

TEST_CASE("SharedMemory.handlesCompareByMemory", "[atomics]")
{
    // Two handles are equal when they name one memory, whatever path each came by; two memories of one type
    // are not.
    auto const engine = threadsEngine();
    auto const memory = sharedMemoryOf(engine);
    auto const handles = std::vector { memory };
    CHECK(handles.front() == memory);
    CHECK(SharedMemory { isoline::api::testing::RuntimeAccess::linearMemoryOf(memory) } == memory);
    CHECK_FALSE(sharedMemoryOf(engine) == memory);
}

TEST_CASE("SharedMemory.hostReachesItsCallersSharedMemory", "[atomics]")
{
    // A host function reaches its caller's shared memory as a handle (D5), and nothing for an unshared one or
    // past the caller's memories.
    auto const engine = threadsEngine();
    auto reached = std::vector<bool> {};
    auto imports = Imports {};
    imports.define(
        "env",
        "host",
        isoline::binary::FuncType {},
        isoline::api::makeHostFunction(
            [&](isoline::api::HostContext& context,
                std::span<Value const> /*arguments*/,
                std::span<Value> /*results*/) noexcept -> std::expected<void, isoline::api::Abrupt> {
                auto shared = isoline::api::callerSharedMemory(context, 0);
                reached.push_back(shared.has_value());
                reached.push_back(isoline::api::callerSharedMemory(context, 1).has_value());
                reached.push_back(isoline::api::callerSharedMemory(context, 2).has_value());
                if (shared)
                    std::ignore = shared->atomicStore<uint32_t>(8, 42);
                return {};
            }));
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    auto const instance = store.instantiate(loadText(engine, R"((module (import "env" "host" (func $host))
            (memory 1 1 shared) (memory 1)
            (func (export "run") (result i32) (call $host) (i32.atomic.load (i32.const 8)))))"),
                                            imports);
    REQUIRE(instance.has_value());
    CHECK(callI32(*instance, "run") == std::vector { 42U });
    CHECK(reached == std::vector { true, false, false });
}

TEST_CASE("Imports.resolveMatchesSharedMemory", "[atomics]")
{
    // A shared memory satisfies a memory import its type fits, and nothing else bound under that name: not
    // a function import, nor a memory import of another sharing.
    auto const engine = threadsEngine();
    auto const imports = importsOf(sharedMemoryOf(engine));
    auto const resolve = [&](std::string_view text) {
        return imports.resolve(loadText(engine, text));
    };
    CHECK(resolve(R"((module (import "env" "mem" (memory 1 1 shared))))")
          == std::vector { Linkage::Satisfied });
    CHECK(resolve(R"((module (import "env" "mem" (memory 1 2 shared))))")
          == std::vector { Linkage::Satisfied });
    CHECK(resolve(R"((module (import "env" "mem" (memory 1))))") == std::vector { Linkage::Unsatisfied });
    CHECK(resolve(R"((module (import "env" "mem" (func))))") == std::vector { Linkage::Unsatisfied });
}

TEST_CASE("Threads.sharedMemoryImportedOnceIntoAStore", "[atomics]")
{
    // A store imports a shared memory once, however many of its instances bind it: the second instantiation
    // links to the memory the first imported, and both see one word.
    auto const engine = threadsEngine();
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    auto const module = loadText(engine, WaitingGuest);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    auto const first = store.instantiate(module, imports);
    REQUIRE(first.has_value());
    auto const second = store.instantiate(module, imports);
    REQUIRE(second.has_value());
    CHECK(store.used(Limit::Memories) == 1);
    for (auto const* instance: { &*first, &*second })
    {
        auto const count = instance->function("count");
        REQUIRE(count.has_value());
        REQUIRE(instance->call(*count, std::array<Value, 1> { I32 { 3 } }, std::span<Value> {}).has_value());
    }
    CHECK(memory.atomicLoad<uint32_t>(0) == 6U);
}

TEST_CASE("Threads.ownSharedMemoryBoundAgainIsNotImportedAgain", "[atomics]")
{
    // A shared memory an instance of the store defined and exported, bound to another of its instances, is
    // that memory: one address, charged once against the memory count.
    auto const engine = threadsEngine();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    auto const owner = store.instantiate(loadText(engine, R"((module (memory (export "m") 1 2 shared)
            (func (export "put") (param i32) (i32.atomic.store (i32.const 8) (local.get 0)))))"),
                                         Imports {});
    REQUIRE(owner.has_value());
    auto const shared = owner->sharedMemory("m");
    REQUIRE(shared.has_value());
    auto imports = Imports {};
    imports.define("env", "m", *shared);
    auto const user = store.instantiate(loadText(engine, R"((module (import "env" "m" (memory 1 2 shared))
            (func (export "get") (result i32) (i32.atomic.load (i32.const 8)))))"),
                                        imports);
    REQUIRE(user.has_value());
    CHECK(store.used(Limit::Memories) == 1);
    auto const put = owner->function("put");
    REQUIRE(put.has_value());
    REQUIRE(owner->call(*put, std::array<Value, 1> { I32 { 7 } }, std::span<Value> {}).has_value());
    CHECK(callI32(*user, "get") == std::vector { 7U });
}

TEST_CASE("Threads.sharedImportPastTheMemoryLimitIsRefused", "[atomics]")
{
    // Importing a shared memory adds one to the store's memories, so a store at its limit refuses the
    // instantiation, and keeps no reservation of the memory: raising nothing, it refuses the next one alike.
    auto const engine = threadsEngine();
    auto const memory = sharedMemoryOf(engine);
    auto limits = StoreLimits {};
    limits.maxMemories = 0;
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator, StoreOptions { .limits = limits, .observer = nullptr } };
    auto const module = loadText(engine, WaitingGuest);
    auto const refused = InstantiateError { isoline::api::LimitExceeded { Limit::Memories } };
    for ([[maybe_unused]] auto const attempt: std::views::iota(0, 2))
    {
        auto const linked = store.instantiate(module, importsOf(memory));
        REQUIRE_FALSE(linked.has_value());
        CHECK(linked.error() == refused);
        CHECK(store.used(Limit::Memories) == 0);
    }
}

TEST_CASE("Threads.refusedSharedImportKeepsTheEarlierOnes", "[atomics]")
{
    // A store at its memory limit refuses a second shared memory, and releases only what that
    // instantiation imported: the memory an earlier one imported stays, and binding it again links.
    auto const engine = threadsEngine();
    auto memory = sharedMemoryOf(engine);
    auto const other = sharedMemoryOf(engine);
    auto limits = StoreLimits {};
    limits.maxMemories = 1;
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator, StoreOptions { .limits = limits, .observer = nullptr } };
    auto const module = loadText(engine, WaitingGuest);
    auto const first = store.instantiate(module, importsOf(memory));
    REQUIRE(first.has_value());

    auto const refused = store.instantiate(module, importsOf(other));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == InstantiateError { isoline::api::LimitExceeded { Limit::Memories } });
    CHECK(store.used(Limit::Memories) == 1);

    auto const again = store.instantiate(module, importsOf(memory));
    REQUIRE(again.has_value());
    CHECK(store.used(Limit::Memories) == 1);
    auto const count = again->function("count");
    REQUIRE(count.has_value());
    REQUIRE(again->call(*count, std::array<Value, 1> { I32 { 2 } }, std::span<Value> {}).has_value());
    CHECK(memory.atomicLoad<uint32_t>(0) == 2U);
}

TEST_CASE("Threads.refusedInstantiationReleasesItsSharedImport", "[atomics]")
{
    // A store of one memory refuses each module below: its import does not fit the shared memory (another
    // kind, another sharing, a minimum past its size), or the module's own memory exceeds the limit once the
    // import is in. Each refusal leaves the store as it was, so a module with a memory of its own fits next.
    auto const [text, refusal] = GENERATE(table<std::string_view, InstantiateError>({
        { R"((module (import "env" "mem" (func))))",
          InstantiateError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } } },
        { R"((module (import "env" "mem" (memory 1 1))))",
          InstantiateError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } } },
        { R"((module (import "env" "mem" (memory 2 2 shared))))",
          InstantiateError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } } },
        { R"((module (import "env" "mem" (memory 1 1 shared)) (memory 1)))",
          InstantiateError { isoline::api::LimitExceeded { Limit::Memories } } },
    }));
    CAPTURE(text);
    auto const engine = threadsEngine();
    auto const memory = sharedMemoryOf(engine);
    auto limits = StoreLimits {};
    limits.maxMemories = 1;
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator, StoreOptions { .limits = limits, .observer = nullptr } };

    auto const refused = store.instantiate(loadText(engine, text), importsOf(memory));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == refusal);
    CHECK(store.used(Limit::Memories) == 0);
    CHECK(store.instantiate(loadText(engine, "(module (memory 1))"), Imports {}).has_value());
}

TEST_CASE("Threads.interruptEndsAWaitWithinTheEnginesSlice", "[threading][atomics]")
{
    // A store's own wait environment parks in slices of its engine's EngineConfig::waitInterruptSlice: a wait
    // of no timeout that its store's interrupter interrupts ends Interrupted at the end of the slice it is
    // in, so it lasts one slice at least. The default slice (1 ms) would end it long before. A spurious wake
    // after the interrupt ends a wait early, rightly (a park re-checks the interrupt on every wake), so up to
    // Attempts waits are measured and one must have lasted the slice; under the default slice none does.
    // Where the host has the futex row (Linux), the store's own environment parks on it instead (the next
    // case), so there the store is given a sliced environment of the same slice explicitly: on Linux that
    // explicit environment replaces the engine's EngineConfig::waitInterruptSlice, and the case measures the
    // explicit environment's slice, not the engine's setting.
    constexpr auto Slice = std::chrono::milliseconds { 500 };
    constexpr auto Attempts = 3;
    auto config = EngineConfig { .features = FeatureSet::wasm3().with(Feature::Threads),
                                 .engine = ExecutionEngine::Reference };
    config.waitInterruptSlice = Slice;
    auto const engine = Engine { config };
    auto memory = sharedMemoryOf(engine);
    auto const imports = importsOf(memory);
    auto const module = loadText(engine, WaitingGuest);
    auto measured = 0;
    auto lastedASlice = false;
    while (!lastedASlice && measured < Attempts)
    {
        ++measured;
        auto allocator = HeapMemoryAllocator {};
        auto sliced = SystemWaitEnvironment { Slice };
        auto options = StoreOptions {};
        options.waitEnvironment = hostParksOnTheFutex() ? &sliced : nullptr;
        auto store = Store { engine, allocator, options };
        auto const instance = store.instantiate(module, imports);
        REQUIRE(instance.has_value());
        auto const started = std::chrono::steady_clock::now();
        auto waiting = Worker { [&] {
            auto const waited = waitOn(*instance, 0, 0, -1);
            return std::pair { waited, std::chrono::steady_clock::now() - started };
        } };
        auto const unblock = InterruptOnExit { store.interrupter() };
        REQUIRE(awaitWaiters(memory, 1));
        // Past the waiter's count and into its slice: an interrupt seen before the guest sleeps ends it at
        // once.
        std::this_thread::sleep_for(Slice / 10);
        store.interrupter()->interrupt();
        auto const [waited, lasted] = waiting.result("a guest waiting forever");
        CHECK(waited == WaitResult { TrapCode::Interrupted });
        lastedASlice = lasted >= Slice;
    }
    INFO("waits measured: " << measured);
    CHECK(lastedASlice);
}

TEST_CASE("Threads.onlyAStoreWithThreadsMakesAFutex")
{
    // A store of an engine without Threads, whose guests cannot wait, keeps its slices inline: no futex
    // environment is allocated for it, and its interrupt() calls no system. One with Threads makes its own
    // futex where the host has the row, and none when it is given an environment.
    auto allocator = HeapMemoryAllocator {};
    auto const plain =
        Engine { EngineConfig { .features = FeatureSet::wasm3(), .engine = ExecutionEngine::Reference } };
    auto const plainStore = Store { plain, allocator };
    CHECK(isoline::api::testing::RuntimeAccess::futexWaitEnvironmentOf(plainStore) == nullptr);
    auto const threads = Engine { EngineConfig { .features = FeatureSet::wasm3().with(Feature::Threads),
                                                 .engine = ExecutionEngine::Reference } };
    auto const threadsStore = Store { threads, allocator };
    CHECK((isoline::api::testing::RuntimeAccess::futexWaitEnvironmentOf(threadsStore) != nullptr)
          == hostParksOnTheFutex());
    auto given = SystemWaitEnvironment { std::chrono::milliseconds { 1 } };
    auto options = StoreOptions {};
    options.waitEnvironment = &given;
    auto const givenStore = Store { threads, allocator, options };
    CHECK(isoline::api::testing::RuntimeAccess::futexWaitEnvironmentOf(givenStore) == nullptr);
    // What the component runtime's event loops wait through: the environment the store was given.
    CHECK(&givenStore.waitEnvironment(isoline::api::testing::RuntimeAccess::executionContextKey()) == &given);
}

TEST_CASE("Threads.storesFutexSpinsAsTheEngineSays")
{
    // EngineConfig::parkSpin reaches the waiter of a store's own futex environment: by default none
    // (DefaultParkSpin), so a wait blocks at once, and otherwise as many spin-wait hints as it says.
    CHECK(EngineConfig {}.parkSpin == isoline::api::DefaultParkSpin);
    CHECK(isoline::api::DefaultParkSpin.relaxes == 0);
    if (!hostParksOnTheFutex())
        SKIP("this host has no futex row: a store's own environment parks in slices, and never spins");
    for (auto const spin: { isoline::api::DefaultParkSpin, isoline::api::ParkSpin { .relaxes = 256 } })
    {
        DYNAMIC_SECTION("spin " << spin.relaxes)
        {
            auto config = EngineConfig { .features = FeatureSet::wasm3().with(Feature::Threads),
                                         .engine = ExecutionEngine::Reference };
            config.parkSpin = spin;
            auto const engine = Engine { config };
            auto allocator = HeapMemoryAllocator {};
            auto const store = Store { engine, allocator };
            auto const* const environment =
                isoline::api::testing::RuntimeAccess::futexWaitEnvironmentOf(store);
            REQUIRE(environment != nullptr);
            auto const waiter =
                std::dynamic_pointer_cast<isoline::runtime::ParkWakeWaiter>(environment->interruptWake());
            REQUIRE(waiter != nullptr);
            CHECK(waiter->spin() == spin);
        }
    }
}

TEST_CASE("Threads.interruptEndsAWaitOnTheStoresFutexAtOnce", "[threading][atomics]")
{
    // Where the host has the futex row, a store's own wait environment parks on it (A1-M8): an interrupt ends
    // a wait of no timeout at once, under a slice no test outlasts.
    if (!hostParksOnTheFutex())
        SKIP("this host has no futex row: a store's own environment parks in slices");
    auto config = EngineConfig { .features = FeatureSet::wasm3().with(Feature::Threads),
                                 .engine = ExecutionEngine::Reference };
    config.waitInterruptSlice = std::chrono::hours { 1 };
    auto const engine = Engine { config };
    auto memory = sharedMemoryOf(engine);
    auto const module = loadText(engine, WaitingGuest);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    auto const instance = store.instantiate(module, importsOf(memory));
    REQUIRE(instance.has_value());
    auto waiting = Worker { [&] { return waitOn(*instance, 0, 0, -1); } };
    REQUIRE(awaitWaiters(memory, 1));
    store.interrupter()->interrupt();
    CHECK(waiting.result("a guest waiting forever") == WaitResult { TrapCode::Interrupted });
}

namespace
{

/// Counts the Atomic polls a store with it as its poll observer reaches.
class AtomicPollCounter final: public IPollObserver
{
  public:
    void onPoll(PollSite site) noexcept override
    {
        if (site == PollSite::Atomic)
            _count.fetch_add(1, std::memory_order_relaxed);
    }

    /// The Atomic polls seen so far.
    [[nodiscard]] uint64_t count() const noexcept { return _count.load(std::memory_order_relaxed); }

  private:
    std::atomic<uint64_t> _count { 0 };
};

/// The compiled engine with the threads proposal for this host, compiling the observer-only poll sites as
/// @p observerPolls says.
[[nodiscard]] Engine compiledThreadsEngine(isoline::compiler::ObserverPolls observerPolls)
{
    auto config =
        EngineConfig { .features = isoline::api::compiledPart(FeatureSet::wasm3().with(Feature::Threads)),
                       .engine = ExecutionEngine::Compiled };
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    config.observerPolls = observerPolls;
    return Engine { std::move(config) };
}

/// A module with an observer-only poll site: an atomic load before its result.
constexpr auto AtomicGuest = std::string_view {
    R"((module (memory 1) (func (export "f") (result i32) (i32.atomic.load (i32.const 0)))))"
};

} // namespace

TEST_CASE("Store.observerRefusesModuleWithoutObserverPolls", "[atomics]")
{
    // P21 D10: code compiled without the Atomic poll would run past the observer unseen, so a store with a
    // poll observer refuses it; a store without one runs the same code, and an engine that emits the sites
    // gives code the observed store runs, its observer seeing the poll.
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("no compiled code runs on this host");
    auto observer = AtomicPollCounter {};
    auto allocator = HeapMemoryAllocator {};
    auto const omitted = compiledThreadsEngine(isoline::compiler::ObserverPolls::Omitted);
    auto const preparation = omitted.prepareThread();
    REQUIRE(preparation.has_value());
    auto const module = loadText(omitted, AtomicGuest);
    auto observed =
        Store { omitted, allocator, StoreOptions { .limits = std::nullopt, .observer = &observer } };
    auto const refused = observed.instantiate(module, Imports {});
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == InstantiateError { ObserverPollsMissing {} });
    // By position too: both routes make the same check.
    auto const refusedByPosition = observed.instantiateByPosition(module, std::span<Extern const> {});
    REQUIRE_FALSE(refusedByPosition.has_value());
    CHECK(refusedByPosition.error() == InstantiateError { ObserverPollsMissing {} });
    auto unobserved = Store { omitted, allocator };
    CHECK(unobserved.instantiate(module, Imports {}).has_value());

    auto const emitted = compiledThreadsEngine(isoline::compiler::ObserverPolls::Emitted);
    auto const emittedModule = loadText(emitted, AtomicGuest);
    auto store = Store { emitted, allocator, StoreOptions { .limits = std::nullopt, .observer = &observer } };
    auto const instance = store.instantiate(emittedModule, Imports {});
    REQUIRE(instance.has_value());
    auto const function = instance->function("f");
    REQUIRE(function.has_value());
    auto results = std::array<Value, 1> {};
    REQUIRE(instance->call(*function, std::span<Value const> {}, results).has_value());
    CHECK(observer.count() == 1);
}

TEST_CASE("Store.observerAcceptsAtomicFreeModuleWithoutObserverPolls", "[atomics]")
{
    // A module without an observer-only site is the same code either way: an observed store runs it whatever
    // the engine compiled, even with a shared memory, which polls nothing by being there.
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("no compiled code runs on this host");
    auto observer = AtomicPollCounter {};
    auto allocator = HeapMemoryAllocator {};
    auto const engine = compiledThreadsEngine(isoline::compiler::ObserverPolls::Omitted);
    auto const preparation = engine.prepareThread();
    REQUIRE(preparation.has_value());
    auto const module = loadText(
        engine, R"((module (memory 1 1 shared) (func (export "f") (result i32) (i32.load (i32.const 0)))))");
    auto store = Store { engine, allocator, StoreOptions { .limits = std::nullopt, .observer = &observer } };
    CHECK(store.instantiate(module, Imports {}).has_value());
}
