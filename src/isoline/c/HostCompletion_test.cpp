// SPDX-License-Identifier: Apache-2.0
//
// Asynchronous host functions from C (the P17b amendment's Task 7): a start callback bound by name to a WIT
// `async func`, its counted completion settled during the start or from another thread, the results built by
// a C producer on the store's thread, a failure locking the store down, a second settlement and a
// cancellation nobody asked for refused (not aborted), a cancel request answered, a completion released
// unsettled abandoning the call, a settlement after the store is gone doing nothing, and releases racing
// settlements. The cases a C program sees are tests/c/async_test.c.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <ranges>
#include <string_view>
#include <thread>
#include <utility>

#include <isoline/c/isoline.h>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/testing/JoiningThread.hpp>

using isoline::testing::JoiningThread;

namespace
{

/// The longest a test waits for the store before it fails, in nanoseconds.
constexpr auto Deadline = uint64_t { 10'000'000'000 };

/// The host's WIT: one asynchronous function.
constexpr auto HostWit = std::string_view { R"(package local:host;

interface api {
  slow: async func(x: u32) -> u32;
}
)" };

/// Imports local:host/api and re-exports `slow`.
constexpr auto UsesHost = std::string_view { R"((component
  (import "local:host/api" (instance $api
    (export "slow" (func async (param "x" u32) (result u32)))
  ))
  (alias export $api "slow" (func $slow))
  (export "slow" (func $slow))
))" };

/// The code of @p error, which it deletes; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = error == nullptr ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// The failure of the trap an error of code CALL holds, which it deletes; 0 for another error.
auto trapFailureOf(isoline_error_t* error) -> isoline_call_failure_t
{
    auto const* trap = static_cast<wasm_trap_t const*>(nullptr);
    auto const failure = error != nullptr && isoline_error_trap(error, &trap) ? isoline_trap_failure(trap)
                                                                              : isoline_call_failure_t { 0 };
    isoline_error_delete(error);
    return failure;
}

/// The u32 at root 0 of @p values.
auto u32Of(isoline_component_values_t const* values) -> uint32_t
{
    auto value = isoline_component_value_t {};
    REQUIRE(isoline_component_values_root(values, 0, &value) == nullptr);
    return static_cast<uint32_t>(isoline_component_value_scalar_bits(values, value));
}

/// What a producer does and saw: the value it builds, the thread it ran on, its runs and its finalizer's.
struct Producer
{
    uint32_t value = 0;                ///< What it builds.
    std::atomic<int> runs { 0 };       ///< How often it ran.
    std::atomic<int> finalized { 0 };  ///< How often its finalizer ran.
    std::thread::id thread {};         ///< The thread it ran on.
    isoline_error_code_t failWith = 0; ///< An error it returns instead; 0 for none.
};

auto ISOLINE_CALL produce(void* context, isoline_component_value_builder_t* results) -> isoline_error_t*
{
    auto& producer = *static_cast<Producer*>(context);
    ++producer.runs;
    producer.thread = std::this_thread::get_id();
    if (producer.failWith != 0)
        return isoline_error_new(producer.failWith, "the producer failed", 19);
    return isoline_component_value_builder_scalar(results, producer.value);
}

void ISOLINE_CALL finalizeProducer(void* context)
{
    ++static_cast<Producer*>(context)->finalized;
}

/// Resolves @p completion with @p producer.
auto resolveWith(isoline_host_completion_t* completion, Producer& producer) -> isoline_error_t*
{
    return isoline_host_completion_resolve(completion, produce, &producer, finalizeProducer);
}

/// A thread of the test's that runs what it is handed, in order.
class Worker
{
  public:
    Worker():
        _thread { [this] {
            while (auto job = next())
                job();
        } }
    {
    }
    Worker(Worker const&) = delete;
    Worker(Worker&&) = delete;
    Worker& operator=(Worker const&) = delete;
    Worker& operator=(Worker&&) = delete;
    ~Worker()
    {
        {
            auto const lock = std::lock_guard { _mutex };
            _stopping = true;
        }
        _ready.notify_all();
    }

    /// Runs @p job on the worker's thread.
    void post(std::function<void()> job)
    {
        {
            auto const lock = std::lock_guard { _mutex };
            _jobs.push_back(std::move(job));
        }
        _ready.notify_all();
    }

  private:
    /// The next job; empty once stopping and none is left.
    auto next() -> std::function<void()>
    {
        auto lock = std::unique_lock { _mutex };
        _ready.wait(lock, [this] { return _stopping || !_jobs.empty(); });
        if (_jobs.empty())
            return {};
        auto job = std::move(_jobs.front());
        _jobs.pop_front();
        return job;
    }

    std::mutex _mutex;
    std::condition_variable _ready;
    std::deque<std::function<void()>> _jobs;
    bool _stopping = false;
    JoiningThread _thread; ///< Last: joined first, before the queue ends.
};

/// What the start callback does with the call's argument and its completion (one reference, its to release).
using Start = std::function<void(uint32_t, isoline_host_completion_t*)>;

void ISOLINE_CALL slowStart(void* context,
                            isoline_component_caller_t* /*caller*/,
                            isoline_component_values_t const* arguments,
                            isoline_host_completion_t* completion)
{
    (*static_cast<Start*>(context))(u32Of(arguments), completion);
}

/// What the cancel callback saw.
struct Cancel
{
    int calls = 0;                                   ///< How often it ran.
    int finalized = 0;                               ///< How often its finalizer ran.
    isoline_error_code_t answered = 0xFF;            ///< What answering with cancelled() gave.
    isoline_host_completion_t* completion = nullptr; ///< What it was called with.
};

void ISOLINE_CALL onCancel(void* context, isoline_host_completion_t* completion)
{
    auto& cancel = *static_cast<Cancel*>(context);
    ++cancel.calls;
    cancel.completion = completion;
    cancel.answered = codeOf(isoline_host_completion_cancelled(completion));
}

void ISOLINE_CALL finalizeCancel(void* context)
{
    ++static_cast<Cancel*>(context)->finalized;
}

/// A store with an instance of UsesHost, its `slow` bound to the rig's start.
struct Rig
{
    Rig(): engine { wasm_engine_new() }
    {
        auto const bytes = isoline::component::runtime::testing::componentOfText(UsesHost);
        REQUIRE(isoline_component_new(
                    engine, nullptr, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component)
                == nullptr);
        REQUIRE(isoline_component_interface_new(
                    HostWit.data(), HostWit.size(), "local:host/api", 14, &hostInterface)
                == nullptr);
        REQUIRE(
            isoline_component_interface_bind_async_func(hostInterface, "slow", 4, slowStart, &start, nullptr)
            == nullptr);
        REQUIRE(isoline_component_linker_new(nullptr, &linker) == nullptr);
        REQUIRE(isoline_component_linker_define_interface(linker, hostInterface) == nullptr);
        REQUIRE(isoline_component_store_new(engine, nullptr, &store) == nullptr);
        REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
        REQUIRE(isoline_component_instance_func(instance, "slow", 4, &slow) == nullptr);
    }
    Rig(Rig const&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig const&) = delete;
    Rig& operator=(Rig&&) = delete;
    ~Rig()
    {
        isoline_component_func_delete(slow);
        isoline_component_instance_delete(instance);
        isoline_component_store_delete(store);
        isoline_component_linker_delete(linker);
        isoline_component_interface_delete(hostInterface);
        isoline_component_delete(component);
        wasm_engine_delete(engine);
    }

    /// Starts `slow` with @p x into @p call: the error of what ran at once, else null.
    [[nodiscard]] auto startSlow(uint32_t x, isoline_call_t** call) const -> isoline_error_t*
    {
        auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
        REQUIRE(isoline_component_func_arguments(slow, &builder) == nullptr);
        REQUIRE(isoline_component_value_builder_scalar(builder, x) == nullptr);
        auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
        isoline_component_value_builder_delete(builder);
        auto* const error = isoline_component_func_call_async(slow, arguments, call, nullptr);
        isoline_component_values_delete(arguments);
        return error;
    }

    /// Starts `slow` with @p x.
    [[nodiscard]] auto callSlow(uint32_t x) const -> isoline_call_t*
    {
        auto* call = static_cast<isoline_call_t*>(nullptr);
        REQUIRE(startSlow(x, &call) == nullptr);
        REQUIRE(call != nullptr);
        return call;
    }

    /// Runs the store until @p call resolves: its outcome.
    auto runUntil(isoline_call_t const* call) const -> isoline_run_outcome_t
    {
        auto outcome = isoline_run_outcome_t { 0xFF };
        REQUIRE(isoline_component_store_run_until(store, call, Deadline, &outcome) == nullptr);
        return outcome;
    }

    /// The u32 result of @p call, which must have returned.
    static auto resultOf(isoline_call_t* call) -> uint32_t
    {
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        REQUIRE(isoline_call_take_results(call, &results, &trap) == nullptr);
        REQUIRE(trap == nullptr);
        auto const value = u32Of(results);
        isoline_component_values_delete(results);
        return value;
    }

    Start start;
    wasm_engine_t* engine = nullptr;
    isoline_component_t* component = nullptr;
    isoline_component_interface_t* hostInterface = nullptr;
    isoline_component_linker_t* linker = nullptr;
    isoline_component_store_t* store = nullptr;
    isoline_component_instance_t* instance = nullptr;
    isoline_component_func_t* slow = nullptr;
};

} // namespace

TEST_CASE("hostCompletion.resolveDuringStart", "[c-api][component]")
{
    auto rig = Rig {};
    auto producer = Producer { .value = 0 };
    rig.start = [&](uint32_t x, isoline_host_completion_t* completion) {
        producer.value = x + 1;
        CHECK(resolveWith(completion, producer) == nullptr);
        isoline_host_completion_release(completion);
    };
    auto* call = rig.callSlow(41);
    CHECK(rig.runUntil(call) == ISOLINE_RUN_DONE);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RETURNED);
    CHECK(Rig::resultOf(call) == 42);
    CHECK(producer.runs == 1);
    CHECK(producer.finalized == 1);
    isoline_call_delete(call);
}

TEST_CASE("hostCompletion.resolveFromOtherThread", "[c-api][component][threading]")
{
    auto rig = Rig {};
    auto producer = Producer { .value = 7 };
    auto refused = std::atomic<int> { 0 }; // Catch2 asserts on the test's thread only
    auto worker = Worker {};
    rig.start = [&](uint32_t /*x*/, isoline_host_completion_t* completion) {
        auto* held = isoline_host_completion_copy(completion);
        CHECK(held == completion);
        isoline_host_completion_release(completion);
        worker.post([&producer, &refused, held] {
            if (auto* error = resolveWith(held, producer); error != nullptr)
            {
                ++refused;
                isoline_error_delete(error);
            }
            isoline_host_completion_release(held);
        });
    };
    auto* call = rig.callSlow(1);
    CHECK(rig.runUntil(call) == ISOLINE_RUN_DONE);
    CHECK(Rig::resultOf(call) == 7);
    CHECK(refused.load() == 0);
    isoline_call_delete(call);
}

TEST_CASE("hostCompletion.producerRunsOnStoreThread", "[c-api][component][threading]")
{
    auto rig = Rig {};
    auto producer = Producer { .value = 3 };
    auto refused = std::atomic<int> { 0 }; // Catch2 asserts on the test's thread only
    auto worker = Worker {};
    rig.start = [&](uint32_t /*x*/, isoline_host_completion_t* completion) {
        worker.post([&producer, &refused, completion] {
            if (auto* error = resolveWith(completion, producer); error != nullptr)
            {
                ++refused;
                isoline_error_delete(error);
            }
            isoline_host_completion_release(completion);
        });
    };
    auto* call = rig.callSlow(1);
    CHECK(rig.runUntil(call) == ISOLINE_RUN_DONE);
    CHECK(refused.load() == 0);
    CHECK(producer.runs == 1);
    CHECK(producer.thread == std::this_thread::get_id());
    CHECK(Rig::resultOf(call) == 3);
    isoline_call_delete(call);
}

TEST_CASE("hostCompletion.failLocksDown", "[c-api][component]")
{
    SECTION("during the start: the call fails at once")
    {
        auto rig = Rig {};
        rig.start = [&](uint32_t /*x*/, isoline_host_completion_t* completion) {
            CHECK(isoline_host_completion_fail(completion, 7) == nullptr);
            isoline_host_completion_release(completion);
        };
        auto* call = static_cast<isoline_call_t*>(nullptr);
        CHECK(trapFailureOf(rig.startSlow(1, &call)) == ISOLINE_CALL_FAILURE_HOST_FAILURE);
        CHECK(call == nullptr);
        CHECK(isoline_component_store_lockdown_state(rig.store) != ISOLINE_STORE_LIVE);
    }
    SECTION("later: the loop that delivers it fails")
    {
        auto rig = Rig {};
        auto* kept = static_cast<isoline_host_completion_t*>(nullptr);
        rig.start = [&](uint32_t /*x*/, isoline_host_completion_t* completion) {
            kept = completion;
        };
        auto* call = rig.callSlow(1);
        CHECK(isoline_host_completion_fail(kept, 7) == nullptr);
        isoline_host_completion_release(kept);
        auto outcome = isoline_run_outcome_t { 0xFF };
        CHECK(trapFailureOf(isoline_component_store_run_until(rig.store, call, Deadline, &outcome))
              == ISOLINE_CALL_FAILURE_HOST_FAILURE);
        CHECK(isoline_component_store_lockdown_state(rig.store) != ISOLINE_STORE_LIVE);
        CHECK(isoline_call_state(call) == ISOLINE_CALL_FAILED);
        isoline_call_delete(call);
    }
}

TEST_CASE("hostCompletion.producerErrorReachesCaller", "[c-api][component]")
{
    auto rig = Rig {};
    auto producer = Producer { .failWith = ISOLINE_ERROR_EMBEDDER };
    rig.start = [&](uint32_t /*x*/, isoline_host_completion_t* completion) {
        CHECK(resolveWith(completion, producer) == nullptr);
        isoline_host_completion_release(completion);
    };
    auto* call = static_cast<isoline_call_t*>(nullptr);
    auto* error = rig.startSlow(1, &call);
    REQUIRE(error != nullptr);
    auto const message =
        std::string_view { isoline_error_message(error), isoline_error_message_length(error) };
    CHECK(message.find("the producer failed") != std::string_view::npos);
    CHECK(trapFailureOf(error) == ISOLINE_CALL_FAILURE_HOST_FAILURE);
    CHECK(producer.runs == 1);
    CHECK(producer.finalized == 1);
    CHECK(call == nullptr);
}

TEST_CASE("hostCompletion.secondSettleRefused", "[c-api][component]")
{
    auto rig = Rig {};
    auto first = Producer { .value = 5 };
    auto second = Producer { .value = 6 };
    rig.start = [&](uint32_t /*x*/, isoline_host_completion_t* completion) {
        // A cancellation nobody asked for is refused before the settlement, as after it.
        CHECK(codeOf(isoline_host_completion_cancelled(completion)) == ISOLINE_ERROR_INVALID_ARGUMENT);
        CHECK(resolveWith(completion, first) == nullptr);
        CHECK(codeOf(resolveWith(completion, second)) == ISOLINE_ERROR_INVALID_ARGUMENT);
        CHECK(codeOf(isoline_host_completion_fail(completion, 1)) == ISOLINE_ERROR_INVALID_ARGUMENT);
        CHECK(codeOf(isoline_host_completion_cancelled(completion)) == ISOLINE_ERROR_INVALID_ARGUMENT);
        isoline_host_completion_release(completion);
    };
    auto* call = rig.callSlow(1);
    CHECK(rig.runUntil(call) == ISOLINE_RUN_DONE);
    CHECK(Rig::resultOf(call) == 5);
    CHECK(second.runs == 0);
    CHECK(second.finalized == 1);
    isoline_call_delete(call);
}

TEST_CASE("hostCompletion.cancelRequested", "[c-api][component]")
{
    auto rig = Rig {};
    auto cancel = Cancel {};
    auto late = Producer { .value = 9 };
    auto* kept = static_cast<isoline_host_completion_t*>(nullptr);
    rig.start = [&](uint32_t /*x*/, isoline_host_completion_t* completion) {
        CHECK(isoline_host_completion_on_cancel(completion, onCancel, &cancel, finalizeCancel) == nullptr);
        CHECK(codeOf(isoline_host_completion_on_cancel(completion, onCancel, &cancel, finalizeCancel))
              == ISOLINE_ERROR_INVALID_ARGUMENT);
        kept = completion;
    };
    auto* call = rig.callSlow(1);
    CHECK(cancel.finalized == 1); // the refused second registration's
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RUNNING);
    REQUIRE(isoline_call_cancel(call) == nullptr);
    CHECK(cancel.calls == 1);
    CHECK(cancel.completion == kept);
    CHECK(cancel.answered == 0);
    // After the request, the first settlement won: the rest do nothing.
    CHECK(resolveWith(kept, late) == nullptr);
    CHECK(rig.runUntil(call) == ISOLINE_RUN_DONE);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_CANCELLED);
    CHECK(late.runs == 0);
    CHECK(late.finalized == 1);
    CHECK(cancel.finalized == 2);
    isoline_host_completion_release(kept);
    isoline_call_delete(call);
}

TEST_CASE("hostCompletion.releasedUnsettledAbandons", "[c-api][component]")
{
    auto rig = Rig {};
    rig.start = [](uint32_t /*x*/, isoline_host_completion_t* completion) {
        isoline_host_completion_release(completion);
    };
    auto* call = rig.callSlow(1);
    // Nothing the host owes can resolve it: the loop is idle, and stays so.
    CHECK(rig.runUntil(call) == ISOLINE_RUN_IDLE);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RUNNING);
    auto result = isoline_tick_result_t { 0xFF };
    REQUIRE(isoline_component_store_tick(rig.store, &result) == nullptr);
    CHECK(result == ISOLINE_TICK_IDLE);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LIVE);
    isoline_call_delete(call);
}

TEST_CASE("hostCompletion.settleAfterStoreDeleteIsNoOp", "[c-api][component][threading]")
{
    auto producer = Producer { .value = 1 };
    auto* kept = static_cast<isoline_host_completion_t*>(nullptr);
    {
        auto rig = Rig {};
        rig.start = [&](uint32_t /*x*/, isoline_host_completion_t* completion) {
            kept = completion;
        };
        auto* call = rig.callSlow(1);
        isoline_call_delete(call);
    }
    REQUIRE(kept != nullptr);
    auto settled = std::atomic<int> { 0 };
    {
        auto worker = Worker {};
        worker.post([&] {
            // Every settlement does nothing once the store is gone, the second as the first.
            if (resolveWith(kept, producer) == nullptr)
                ++settled;
            if (isoline_host_completion_fail(kept, 1) == nullptr)
                ++settled;
            if (isoline_host_completion_on_cancel(kept, onCancel, nullptr, nullptr) == nullptr)
                ++settled;
            isoline_host_completion_release(kept);
            ++settled;
        });
    } // the worker ran it
    CHECK(settled.load() == 4);
    CHECK(producer.runs == 0);
    CHECK(producer.finalized == 1);
}

TEST_CASE("hostCompletion.releaseRacesSettle", "[c-api][component][threading]")
{
    auto rig = Rig {};
    constexpr auto Rounds = 10'000;
    auto producers = std::deque<Producer> {};
    auto refused = std::atomic<int> { 0 }; // Catch2 asserts on the test's thread only
    auto settledOnce = 0;
    {
        auto worker = Worker {};
        rig.start = [&](uint32_t x, isoline_host_completion_t* completion) {
            auto& producer = producers.emplace_back();
            producer.value = x;
            auto* held = isoline_host_completion_copy(completion);
            worker.post([&producer, &refused, held] {
                if (auto* error = resolveWith(held, producer); error != nullptr)
                {
                    ++refused;
                    isoline_error_delete(error);
                }
                isoline_host_completion_release(held);
            });
            // The store's thread lets go of its own while the worker settles.
            isoline_host_completion_release(completion);
        };
        for (auto const round: std::views::iota(0, Rounds))
        {
            auto* call = rig.callSlow(static_cast<uint32_t>(round));
            if (rig.runUntil(call) == ISOLINE_RUN_DONE && Rig::resultOf(call) == static_cast<uint32_t>(round))
                ++settledOnce;
            isoline_call_delete(call);
        }
    } // the worker ran every settlement and let go of every completion
    rig.start = {};
    CHECK(refused.load() == 0);
    CHECK(settledOnce == Rounds);
    auto const runs = std::ranges::count_if(
        producers, [](Producer const& producer) { return producer.runs == 1 && producer.finalized == 1; });
    CHECK(runs == Rounds);
}

TEST_CASE("hostCompletion.nullArgumentsRefused", "[c-api][component]")
{
    auto producer = Producer {};
    CHECK(isoline_host_completion_copy(nullptr) == nullptr);
    isoline_host_completion_release(nullptr);
    CHECK(codeOf(resolveWith(nullptr, producer)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(producer.finalized == 1);
    CHECK(codeOf(isoline_host_completion_fail(nullptr, 0)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_host_completion_cancelled(nullptr)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_host_completion_on_cancel(nullptr, onCancel, nullptr, nullptr))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_component_interface_bind_async_func(nullptr, "slow", 4, slowStart, nullptr, nullptr))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("hostCompletion.settleRacesStoreTeardown", "[c-api][component][threading]")
{
    // A completion settled on another thread while its store is deleted: the settlement lands, or does
    // nothing, and the producer runs at most once and is finalized once; never a use of the store after its
    // end.
    constexpr auto Rounds = 200;
    for (auto const round: std::views::iota(0, Rounds))
    {
        auto producer = Producer { .value = static_cast<uint32_t>(round) };
        auto* kept = static_cast<isoline_host_completion_t*>(nullptr);
        auto rig = std::optional<Rig> { std::in_place };
        rig->start = [&](uint32_t /*x*/, isoline_host_completion_t* completion) {
            kept = completion;
        };
        auto* call = rig->callSlow(1);
        REQUIRE(kept != nullptr);
        {
            auto const settler = isoline::testing::JoiningThread { [&] {
                isoline_error_delete(resolveWith(kept, producer));
                isoline_host_completion_release(kept);
            } };
            isoline_call_delete(call);
            rig.reset(); // the store's end, racing the settlement
        }
        CHECK(producer.runs <= 1);
        CHECK(producer.finalized == 1);
    }
}
