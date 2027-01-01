// SPDX-License-Identifier: Apache-2.0
// core::async coroutines as asynchronous host functions (api/typed/AsyncTask.hpp): a Task that returns at
// once resolves the call during its start; one parked on an executor learns of the call's cancellation
// through its stop token; one that throws fails the call.
#include <core/async/AsyncQueue.hpp>
#include <core/async/Cancellation.hpp>
#include <core/async/IExecutor.hpp>
#include <core/async/Offload.hpp>
#include <core/async/ResumeOn.hpp>
#include <core/async/StopToken.hpp>
#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <core/async/testing/ManualExecutor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/api/typed/AsyncTask.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::component::api::ComponentCallError;
using isoline::component::api::ComponentCallFailure;
using isoline::component::api::ComponentConfig;
using isoline::component::api::ComponentInstance;
using isoline::component::api::ComponentStore;
using isoline::component::api::IAsyncHostComponentFunction;
using isoline::component::api::Linker;
using isoline::component::api::PendingCall;
using isoline::component::api::PendingState;
using isoline::component::api::RunOutcome;
using isoline::component::api::testing::ApiHarness;
using isoline::component::api::testing::instanceOf;
using isoline::component::api::testing::lookup;
using isoline::component::api::testing::require;
using isoline::component::api::testing::u32Of;
using isoline::component::api::typed::asyncFunctionType;
using isoline::component::api::typed::makeTaskHostFunction;
using isoline::component::api::typed::TaskThrewCode;

namespace
{

/// A component that imports `host: async func(x: u32) -> u32` and exports it again.
constexpr auto Guest = std::string_view { R"((component
  (import "host" (func $host async (param "x" u32) (result u32)))
  (export "host" (func $host))))" };

/// A component that imports `host: async func(x: u32)` and exports it again.
constexpr auto VoidGuest = std::string_view { R"((component
  (import "host" (func $host async (param "x" u32)))
  (export "host" (func $host))))" };

/// A store of @p GuestText, its `host` of @p Signature the asynchronous host function the rig is given.
template <typename Signature = uint32_t(uint32_t), std::string_view const& GuestText = Guest>
struct BasicRig
{
    /// @param host What `host` runs.
    explicit BasicRig(std::shared_ptr<IAsyncHostComponentFunction> host)
    {
        constexpr auto Names = std::to_array<std::string_view>({ "x" });
        auto const spec = asyncFunctionType<Signature>(linker, {}, Names);
        REQUIRE(spec.has_value());
        require(linker.defineAsyncFunction("host", *spec, std::move(host)));
        instance = instanceOf(store.instantiate(component, linker));
    }

    /// Starts `host` with @p x.
    [[nodiscard]] std::expected<PendingCall, ComponentCallError> callAsync(uint32_t x)
    {
        auto const function = lookup(*instance, "host");
        REQUIRE(function.has_value());
        auto builder = instance->argumentsFor(*function);
        REQUIRE(builder.has_value());
        builder->scalar(x);
        auto const args = builder->finish();
        REQUIRE(args.has_value());
        return store.callAsync(*function, *args);
    }

    /// Starts `host` with @p x (REQUIREd to start).
    [[nodiscard]] PendingCall start(uint32_t x)
    {
        auto started = callAsync(x);
        REQUIRE(started.has_value());
        return std::move(*started);
    }

    ApiHarness harness {};
    isoline::component::api::Component component { harness.load(
        isoline::component::runtime::testing::componentOfText(GuestText),
        ComponentConfig { .features = isoline::component::runtime::testing::asyncOptions(
                                          isoline::api::ExecutionEngine::Reference)
                                          .features }) };
    Linker linker { ComponentConfig {} };
    ComponentStore store { harness.store() };
    std::optional<ComponentInstance> instance {};
};

/// A store of Guest.
using Rig = BasicRig<>;

/// A body that parks as ParkOnQueue does, except for 4, on which it throws at once: a call of 4 fails and
/// locks the store down, while one of another argument is parked. When its parked pop ends in a stop, it
/// notes the thread it ended on and that it saw the stop, then lets the stop go on.
struct ParkOrThrow
{
    core::async::AsyncQueue<uint32_t>* queue;     ///< Where it parks.
    std::optional<core::async::StopToken>* token; ///< Where it keeps its stop token.
    std::atomic<bool>* stopSeen;                  ///< Set, last, once its pop ended in the stop.
    std::optional<std::thread::id>* endedOn;      ///< The thread it saw the stop on (read after stopSeen).

    [[nodiscard]] core::async::Task<uint32_t> operator()(uint32_t x) const
    {
        if (x == 4)
            throw std::runtime_error { "the host's coroutine gave up" };
        *token = co_await core::async::thisCoroStopToken();
        try
        {
            auto const item = co_await queue->pop();
            co_return item.value_or(0);
        }
        catch (core::async::OperationCancelled const&)
        {
            *endedOn = std::this_thread::get_id();
            stopSeen->store(true, std::memory_order_release);
            throw;
        }
    }
};

/// A body that parks on a queue and, when the stop ends its pop, returns 77 anyway.
struct ParkAndReturnAnyway
{
    core::async::AsyncQueue<uint32_t>* queue; ///< Where it parks.

    [[nodiscard]] core::async::Task<uint32_t> operator()(uint32_t /*x*/) const
    {
        try
        {
            auto const item = co_await queue->pop();
            co_return item.value_or(0);
        }
        catch (core::async::OperationCancelled const&)
        {
            co_return 77;
        }
    }
};

/// A body that keeps its argument and returns nothing.
struct RecordArgument
{
    std::optional<uint32_t>* seen; ///< Where it keeps the argument.

    [[nodiscard]] core::async::Task<void> operator()(uint32_t x) const
    {
        *seen = x;
        co_return;
    }
};

/// A component that imports `host: async func(x: string) -> u32` and exports it again.
constexpr auto TextGuest = std::string_view { R"((component
  (import "host" (func $host async (param "x" string) (result u32)))
  (export "host" (func $host))))" };

/// A body that keeps its text while a job for a pool waits for a thread, as a path operation does; a stop
/// does not end it, since the job may run already.
struct MeasureOnPool
{
    core::async::IExecutor* pool; ///< Where the job runs.

    [[nodiscard]] core::async::Task<uint32_t> operator()(std::string text) const
    {
        co_return co_await core::async::offload(
            pool, pool, [text = std::move(text)] { return static_cast<uint32_t>(text.size()); });
    }
};

/// A body that hops onto a pool, notes the thread it continues on, and returns three times its argument.
struct HopOntoPool
{
    core::async::IExecutor* pool;              ///< Where it continues.
    std::optional<std::thread::id>* resumedOn; ///< The thread it continued on.

    [[nodiscard]] core::async::Task<uint32_t> operator()(uint32_t x) const
    {
        co_await core::async::ResumeOn { *pool };
        *resumedOn = std::this_thread::get_id();
        co_return x * 3;
    }
};

/// How long a case waits for another thread before it fails.
constexpr auto Deadline = std::chrono::seconds { 10 };

/// Ticks @p store until @p pending resolved, or fails at the Deadline.
void tickUntilResolved(ComponentStore& store, PendingCall const& pending)
{
    auto const until = std::chrono::steady_clock::now() + Deadline;
    while (pending.state() == PendingState::Running)
    {
        if (std::chrono::steady_clock::now() > until)
            FAIL("the call did not resolve within the deadline");
        REQUIRE(store.tick().has_value());
        std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
    }
}

/// A body that keeps its coroutine's stop token and parks on a queue until it holds an item, which it
/// returns. A function object rather than a capturing coroutine lambda: makeTaskHostFunction() keeps the body
/// while its Task runs, so its members outlive the suspension.
struct ParkOnQueue
{
    core::async::AsyncQueue<uint32_t>* queue;     ///< Where it parks.
    std::optional<core::async::StopToken>* token; ///< Where it keeps its stop token.

    [[nodiscard]] core::async::Task<uint32_t> operator()(uint32_t /*x*/) const
    {
        *token = co_await core::async::thisCoroStopToken();
        auto const item = co_await queue->pop();
        co_return item.value_or(0);
    }
};

/// The failure of a call that failed (REQUIREd).
template <typename T>
[[nodiscard]] ComponentCallError failureOf(std::expected<T, ComponentCallError> const& called)
{
    REQUIRE_FALSE(called.has_value());
    return called.error();
}

} // namespace

TEST_CASE("AsyncTask.coroutineResultResolves")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig { makeTaskHostFunction<uint32_t(uint32_t)>(
        [](uint32_t x) -> core::async::Task<uint32_t> { co_return x + 1; }) };
    auto pending = rig.start(4);
    // The Task returned in its first run, inside the call's start: the call resolved then.
    REQUIRE(pending.state() == PendingState::Returned);
    CHECK(u32Of(pending.takeResults()) == 5);
}

TEST_CASE("AsyncTask.stopRequestedOnCancel")
{
    isoline::fiber::testing::requireFiberBackends();
    auto executor = core::async::testing::ManualExecutor {};
    auto queue = core::async::AsyncQueue<uint32_t> { executor, core::async::AsyncQueueOptions {} };
    auto token = std::optional<core::async::StopToken> {};
    auto rig =
        Rig { makeTaskHostFunction<uint32_t(uint32_t)>(ParkOnQueue { .queue = &queue, .token = &token }) };
    auto pending = rig.start(4);
    REQUIRE(token.has_value());
    CHECK_FALSE(token->stop_requested());
    CHECK(pending.state() == PendingState::Running);

    // The cancellation requests the Task's stop, which hands the parked pop back to its executor; resumed
    // there, the Task throws OperationCancelled, and the call resolves cancelled in the loop's next turn.
    REQUIRE(pending.cancel().has_value());
    CHECK(token->stop_requested());
    CHECK(executor.drain() == 1);
    CHECK(rig.store.runUntil(pending) == RunOutcome::Done);
    CHECK(pending.state() == PendingState::Cancelled);
    CHECK(failureOf(pending.takeResults()).failure == ComponentCallFailure::Cancelled);
    CHECK_FALSE(rig.store.isLockedDown());
}

TEST_CASE("AsyncTask.returnsAnywayAfterCancel")
{
    // The first settlement wins after a cancel request, as when Wasmtime's future completes before it is
    // dropped: a Task that handles its stop and returns resolves the call, which is not cancelled.
    isoline::fiber::testing::requireFiberBackends();
    auto executor = core::async::testing::ManualExecutor {};
    auto queue = core::async::AsyncQueue<uint32_t> { executor, core::async::AsyncQueueOptions {} };
    auto rig = Rig { makeTaskHostFunction<uint32_t(uint32_t)>(ParkAndReturnAnyway { .queue = &queue }) };
    auto pending = rig.start(1);
    CHECK(pending.state() == PendingState::Running);
    REQUIRE(pending.cancel().has_value());
    CHECK(executor.drain() == 1);
    CHECK(rig.store.runUntil(pending) == RunOutcome::Done);
    REQUIRE(pending.state() == PendingState::Returned);
    CHECK(u32Of(pending.takeResults()) == 77);
    CHECK_FALSE(rig.store.isLockedDown());
}

TEST_CASE("AsyncTask.exceptionFails")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig { makeTaskHostFunction<uint32_t(uint32_t)>([](uint32_t x) -> core::async::Task<uint32_t> {
        if (x == 4)
            throw std::runtime_error { "the host's coroutine gave up" };
        co_return x;
    }) };
    // It threw in its first run, inside the call's start: the start fails, and the store locks down.
    auto const error = failureOf(rig.callAsync(4));
    REQUIRE(error.failure == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&error.detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->kind == isoline::api::HostFailureKind::Embedder);
    CHECK(failure->code == TaskThrewCode);
    CHECK(TaskThrewCode == 0xA5);
    CHECK(rig.store.isLockedDown());
}

TEST_CASE("AsyncTask.expectedResultResolvesOrFails")
{
    isoline::fiber::testing::requireFiberBackends();
    using Yield = std::expected<uint32_t, isoline::api::HostFailure>;
    auto rig = Rig { makeTaskHostFunction<uint32_t(uint32_t)>([](uint32_t x) -> core::async::Task<Yield> {
        if (x == 4)
            co_return std::unexpected { isoline::api::HostFailure {
                .kind = isoline::api::HostFailureKind::Embedder, .code = 7, .mismatch = std::nullopt } };
        co_return x + 1;
    }) };
    // A value resolves the call; a HostFailure fails it, and locks the store down.
    auto pending = rig.start(5);
    REQUIRE(pending.state() == PendingState::Returned);
    CHECK(u32Of(pending.takeResults()) == 6);
    auto const error = failureOf(rig.callAsync(4));
    REQUIRE(error.failure == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&error.detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->kind == isoline::api::HostFailureKind::Embedder);
    CHECK(failure->code == 7);
    CHECK(rig.store.isLockedDown());
}

TEST_CASE("AsyncTask.voidResultResolves")
{
    isoline::fiber::testing::requireFiberBackends();
    auto seen = std::optional<uint32_t> {};
    auto rig = BasicRig<void(uint32_t), VoidGuest> { makeTaskHostFunction<void(uint32_t)>(
        RecordArgument { .seen = &seen }) };
    auto pending = rig.start(3);
    REQUIRE(pending.state() == PendingState::Returned);
    CHECK(seen == 3);
    auto const results = pending.takeResults();
    REQUIRE(results.has_value());
    CHECK(results->rootCount() == 0);
    CHECK_FALSE(rig.store.isLockedDown());
}

TEST_CASE("AsyncTask.unaskedCancellationFails")
{
    // A Task that throws OperationCancelled although nobody asked for the call's cancellation fails the call,
    // rather than answering a cancellation that was never requested.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig { makeTaskHostFunction<uint32_t(uint32_t)>([](uint32_t x) -> core::async::Task<uint32_t> {
        if (x == 4)
            throw core::async::OperationCancelled {};
        co_return x;
    }) };
    auto const error = failureOf(rig.callAsync(4));
    REQUIRE(error.failure == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&error.detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->code == TaskThrewCode);
    CHECK(rig.store.isLockedDown());
}

TEST_CASE("AsyncTask.stopRequestedOnLockdown")
{
    // The store's lockdown ends a parked call, which requests its Task's stop; the Task's end then is not
    // heard (it settles a call that ended), and the cancellation was not asked for.
    isoline::fiber::testing::requireFiberBackends();
    auto executor = core::async::testing::ManualExecutor {};
    auto queue = core::async::AsyncQueue<uint32_t> { executor, core::async::AsyncQueueOptions {} };
    auto token = std::optional<core::async::StopToken> {};
    auto stopSeen = std::atomic<bool> { false };
    auto endedOn = std::optional<std::thread::id> {};
    auto rig = Rig { makeTaskHostFunction<uint32_t(uint32_t)>(
        ParkOrThrow { .queue = &queue, .token = &token, .stopSeen = &stopSeen, .endedOn = &endedOn }) };
    auto pending = rig.start(1);
    REQUIRE(token.has_value());
    CHECK_FALSE(token->stop_requested());

    CHECK(failureOf(rig.callAsync(4)).failure == ComponentCallFailure::HostFailure);
    REQUIRE(rig.store.isLockedDown());
    CHECK(token->stop_requested());
    CHECK_FALSE(stopSeen.load());
    CHECK(executor.drain() == 1);
    // The Task ended in the stop, which is its behaviour; the call it settled had ended, so it stays failed.
    CHECK(stopSeen.load());
    CHECK(pending.state() == PendingState::Failed);
}

TEST_CASE("AsyncTask.stopRequestedAtTheStoresEnd")
{
    isoline::fiber::testing::requireFiberBackends();
    auto executor = core::async::testing::ManualExecutor {};
    auto queue = core::async::AsyncQueue<uint32_t> { executor, core::async::AsyncQueueOptions {} };
    auto token = std::optional<core::async::StopToken> {};
    auto rig = std::make_optional<Rig>(
        makeTaskHostFunction<uint32_t(uint32_t)>(ParkOnQueue { .queue = &queue, .token = &token }));
    {
        auto const pending = rig->start(1);
        REQUIRE(token.has_value());
        CHECK_FALSE(token->stop_requested());
    }
    // The store goes with the call outstanding: the Task's stop is requested, and it ends unheard.
    rig.reset();
    CHECK(token->stop_requested());
    CHECK(executor.drain() == 1);
}

TEST_CASE("AsyncTask.resumedOnAnotherThread")
{
    // The Task hops onto a pool thread, which ends it: the call settles from there, and the store's thread
    // picks the settlement up in a later turn.
    isoline::fiber::testing::requireFiberBackends();
    auto pool = core::async::ThreadPoolExecutor { 1 };
    auto const caller = std::this_thread::get_id();
    auto resumedOn = std::optional<std::thread::id> {};
    auto rig = Rig { makeTaskHostFunction<uint32_t(uint32_t)>(
        HopOntoPool { .pool = &pool, .resumedOn = &resumedOn }) };
    auto pending = rig.start(5);
    tickUntilResolved(rig.store, pending);
    REQUIRE(pending.state() == PendingState::Returned);
    CHECK(u32Of(pending.takeResults()) == 15);
    REQUIRE(resumedOn.has_value());
    CHECK(*resumedOn != caller);
}

TEST_CASE("AsyncTask.lockdownStopsATaskParkedOnAnotherThread")
{
    // The Task is parked on a pool thread, where its queue resumes it. The store, locked down from this
    // thread, requests its stop: the pool thread ends the Task, concurrently with this thread's store, and
    // nothing races (clang-tsan holds it).
    isoline::fiber::testing::requireFiberBackends();
    auto pool = core::async::ThreadPoolExecutor { 1 };
    auto queue = core::async::AsyncQueue<uint32_t> { pool, core::async::AsyncQueueOptions {} };
    auto token = std::optional<core::async::StopToken> {};
    auto stopSeen = std::atomic<bool> { false };
    auto endedOn = std::optional<std::thread::id> {};
    auto const caller = std::this_thread::get_id();
    auto rig = Rig { makeTaskHostFunction<uint32_t(uint32_t)>(
        ParkOrThrow { .queue = &queue, .token = &token, .stopSeen = &stopSeen, .endedOn = &endedOn }) };
    auto pending = rig.start(1);
    REQUIRE(token.has_value());
    CHECK(pending.state() == PendingState::Running);

    CHECK(failureOf(rig.callAsync(4)).failure == ComponentCallFailure::HostFailure);
    REQUIRE(rig.store.isLockedDown());

    auto const until = std::chrono::steady_clock::now() + Deadline;
    while (!stopSeen.load(std::memory_order_acquire))
    {
        if (std::chrono::steady_clock::now() > until)
            FAIL("the parked Task did not see its stop within the deadline");
        std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
    }
    REQUIRE(endedOn.has_value());
    CHECK(*endedOn != caller);
    CHECK(token->stop_requested());
    CHECK(pending.state() == PendingState::Failed);
}

TEST_CASE("AsyncTask.failedTaskYieldsItsFailureAtOnce")
{
    // What a generated asynchronous binding returns when a handle names no host object: no body runs.
    auto const failure = isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                                     .code = 0xB1,
                                                     .mismatch = std::nullopt };
    auto task = isoline::component::api::typed::failedTask<uint32_t>(failure);
    task.handle().resume();
    REQUIRE(task.done());
    auto const result = task.result();
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().kind == failure.kind);
    CHECK(result.error().code == failure.code);
}

// The arguments stay charged to the store while the host has them: until the call settles, or as long as its
// Task runs on for a caller, or a store, that is gone.
TEST_CASE("AsyncTask.argumentsStayChargedUntilTheTaskEnds")
{
    constexpr auto TextBytes = std::size_t { 64 } << 10U;
    using TextRig = BasicRig<uint32_t(std::string), TextGuest>;
    isoline::fiber::testing::requireFiberBackends();
    auto executor = core::async::testing::ManualExecutor {};
    auto rig = std::make_optional<TextRig>(
        makeTaskHostFunction<uint32_t(std::string)>(MeasureOnPool { .pool = &executor }));
    auto const live = [values = rig->store.liveValues()] {
        auto const budget = values.lock();
        return budget == nullptr ? uint64_t { 0 } : budget->live();
    };
    auto const before = live();
    auto const start = [&rig] {
        auto const function = lookup(*rig->instance, "host");
        REQUIRE(function.has_value());
        auto builder = rig->instance->argumentsFor(*function);
        REQUIRE(builder.has_value());
        builder->string(std::string(TextBytes, 'x'));
        auto const args = builder->finish();
        REQUIRE(args.has_value());
        auto started = rig->store.callAsync(*function, *args);
        REQUIRE(started.has_value());
        return std::move(*started);
    };
    {
        auto settled = start();
        CHECK(live() >= before + TextBytes);
        CHECK(executor.drain() > 0);
        CHECK(rig->store.runUntil(settled) == RunOutcome::Done);
        CHECK(u32Of(settled.takeResults()) == TextBytes);
    }
    CHECK(live() == before);

    // Cancelled, the Task still waits for its job, and the job still has the text.
    {
        auto cancelled = start();
        REQUIRE(cancelled.cancel().has_value());
        CHECK(live() >= before + TextBytes);
        CHECK(executor.drain() > 0);
        CHECK(rig->store.runUntil(cancelled) == RunOutcome::Done);
    }
    CHECK(live() == before);

    // So it is with the store gone, whose budget then counts just that.
    {
        auto const pending = start();
        CHECK(pending.state() == PendingState::Running);
    }
    rig.reset();
    CHECK(live() >= TextBytes);
    CHECK(live() < (2 * TextBytes) + 4'096);
    CHECK(executor.drain() > 0);
    CHECK(live() == 0);
}
