// SPDX-License-Identifier: Apache-2.0
//
// A component store's own loop and async calls through the C API (the P17b amendment's Tasks 5+6): calls
// started with isoline_component_func_call_async() and driven by isoline_component_store_tick() and
// _run_until(), a wake callback told from any thread when the loop has work and finalized after its last
// wake, a run_until() that times out or is interrupted without running embedder code, cancellation, a call
// handle let go of or outliving its store, the loop refused from inside the store, and no thread made.
// Asynchronous host functions from C come with Task 7: here a C++ one is defined on the C linker's own
// Linker.

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <ranges>
#include <string_view>
#include <thread>
#include <utility>

#include <isoline/c/detail/ComponentStoreContext.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/testing/JoiningThread.hpp>

#ifdef __APPLE__
    #include <mach/mach.h>
#endif
#ifndef _WIN32
    #include <sys/time.h>
#endif

namespace componentApi = isoline::component::api;
using isoline::testing::JoiningThread;

namespace
{

/// The longest a test waits for another thread before it fails.
constexpr auto Deadline = std::chrono::seconds { 10 };

/// Imports the host's `host: async func(x: u32) -> u32` and the synchronous `probe`, and re-exports both.
constexpr auto Guest = std::string_view { R"((component
  (import "host" (func $host async (param "x" u32) (result u32)))
  (import "probe" (func $probe))
  (export "host" (func $host))
  (export "probe" (func $probe))
))" };

using HostResult = std::expected<void, isoline::api::HostFailure>;
using Completion = std::shared_ptr<componentApi::IHostCompletion>;

/// An asynchronous host function running a test's body.
class AsyncBody final: public componentApi::IAsyncHostComponentFunction
{
  public:
    using Body = std::function<HostResult(
        componentApi::HostComponentContext&, isoline::component::canonical::Values, Completion)>;

    explicit AsyncBody(Body body): _body { std::move(body) } {}

    [[nodiscard]] auto start(componentApi::HostComponentContext& context,
                             isoline::component::canonical::Values args,
                             Completion completion) noexcept -> HostResult override
    {
        return _body(context, std::move(args), std::move(completion));
    }

  private:
    Body _body;
};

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

/// Produces the u32 @p value.
auto returning(uint32_t value)
{
    return [value](isoline::component::canonical::ValueBuilder& results) -> HostResult {
        results.scalar(value);
        return {};
    };
}

/// What the wake callback saw: how often it ran, and whether its finalizer did.
struct Wakes
{
    std::mutex mutex;
    std::condition_variable woken;
    int count = 0;                                            ///< Wakes so far.
    int finalized = 0;                                        ///< Finalizer runs so far.
    std::thread::id storeThread = std::this_thread::get_id(); ///< The thread that drives the store.
    /// Wakes the interrupt ran: on another thread than the store's, or inside a signal handler.
    std::atomic<int> foreign { 0 };

    /// Waits until a wake came after @p seen wakes. @return Whether one came before the deadline.
    auto waitPast(int seen) -> bool
    {
        auto lock = std::unique_lock { mutex };
        return woken.wait_for(lock, Deadline, [&] { return count > seen; });
    }

    /// The wakes so far.
    auto wakes() -> int
    {
        auto const lock = std::lock_guard { mutex };
        return count;
    }
};

/// Whether a signal handler is interrupting a store: a wake then is the interrupt's.
std::atomic<bool> interruptingFromSignal { false };

void ISOLINE_CALL wake(void* context)
{
    auto& wakes = *static_cast<Wakes*>(context);
    if (interruptingFromSignal.load() || std::this_thread::get_id() != wakes.storeThread)
        ++wakes.foreign;
    {
        auto const lock = std::lock_guard { wakes.mutex };
        ++wakes.count;
    }
    wakes.woken.notify_all();
}

void ISOLINE_CALL finalizeWakes(void* context)
{
    auto& wakes = *static_cast<Wakes*>(context);
    auto const lock = std::lock_guard { wakes.mutex };
    ++wakes.finalized;
}

/// Which wake callback a rig's store has.
enum class WithWake : uint8_t
{
    No,
    Yes,
};

/// A store with an instance of Guest, its `host` running the test's body and its `probe` the test's probe.
struct Rig
{
    explicit Rig(WithWake withWake = WithWake::No): engine { wasm_engine_new() }
    {
        auto const bytes = isoline::component::runtime::testing::componentOfText(Guest);
        REQUIRE(isoline_component_new(
                    engine, nullptr, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component)
                == nullptr);
        REQUIRE(isoline_component_linker_new(nullptr, &linker) == nullptr);
        auto& cxx = linker->linker;
        auto const u32 = cxx.types().primitive(isoline::component::types::ValueKind::U32);
        REQUIRE(cxx.defineAsyncFunction(
                       "host",
                       componentApi::FunctionTypeSpec { .params = { { "x", u32 } },
                                                        .result = u32,
                                                        .asyncness =
                                                            isoline::component::binary::Asyncness::Async },
                       std::make_shared<AsyncBody>([this](componentApi::HostComponentContext& context,
                                                          isoline::component::canonical::Values args,
                                                          Completion completion) {
                           return host(context, std::move(args), std::move(completion));
                       }))
                    .has_value());
        REQUIRE(cxx.defineFunction("probe",
                                   componentApi::FunctionTypeSpec {},
                                   componentApi::testing::hostFunction(
                                       [this](componentApi::HostComponentContext&,
                                              isoline::component::canonical::Values const&,
                                              isoline::component::canonical::ValueBuilder&) -> HostResult {
                                           if (probe)
                                               probe();
                                           return {};
                                       }))
                    .has_value());
        REQUIRE(isoline_component_store_options_new(&options) == nullptr);
        if (withWake == WithWake::Yes)
            REQUIRE(isoline_component_store_options_set_wake_callback(options, wake, &wakes, finalizeWakes)
                    == nullptr);
        REQUIRE(isoline_component_store_new(engine, options, &store) == nullptr);
        REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
        REQUIRE(isoline_component_instance_func(instance, "host", 4, &hostFunc) == nullptr);
        REQUIRE(isoline_component_instance_func(instance, "probe", 5, &probeFunc) == nullptr);
    }
    Rig(Rig const&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig const&) = delete;
    Rig& operator=(Rig&&) = delete;
    ~Rig()
    {
        isoline_component_func_delete(probeFunc);
        isoline_component_func_delete(hostFunc);
        isoline_component_instance_delete(instance);
        isoline_component_store_delete(store);
        isoline_component_store_options_delete(options);
        isoline_component_linker_delete(linker);
        isoline_component_delete(component);
        wasm_engine_delete(engine);
    }

    /// Starts `host` with @p x.
    [[nodiscard]] auto callHost(uint32_t x) const -> isoline_call_t*
    {
        auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
        REQUIRE(isoline_component_func_arguments(hostFunc, &builder) == nullptr);
        REQUIRE(isoline_component_value_builder_scalar(builder, x) == nullptr);
        auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
        isoline_component_value_builder_delete(builder);
        auto* call = static_cast<isoline_call_t*>(nullptr);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        REQUIRE(isoline_component_func_call_async(hostFunc, arguments, &call, &trap) == nullptr);
        CHECK(trap == nullptr);
        isoline_component_values_delete(arguments);
        REQUIRE(call != nullptr);
        return call;
    }

    /// Calls `probe` synchronously.
    void callProbe() const
    {
        auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
        REQUIRE(isoline_component_func_arguments(probeFunc, &builder) == nullptr);
        auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
        isoline_component_value_builder_delete(builder);
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_func_call(probeFunc, arguments, &results, nullptr) == nullptr);
        isoline_component_values_delete(results);
        isoline_component_values_delete(arguments);
    }

    /// The u32 result of @p call, which must have returned.
    static auto resultOf(isoline_call_t* call) -> uint32_t
    {
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        REQUIRE(isoline_call_take_results(call, &results, &trap) == nullptr);
        REQUIRE(trap == nullptr);
        auto root = isoline_component_value_t {};
        REQUIRE(isoline_component_values_root(results, 0, &root) == nullptr);
        auto const value = static_cast<uint32_t>(isoline_component_value_scalar_bits(results, root));
        isoline_component_values_delete(results);
        return value;
    }

    Wakes wakes;
    std::function<HostResult(
        componentApi::HostComponentContext&, isoline::component::canonical::Values, Completion)>
        host;
    std::function<void()> probe;
    wasm_engine_t* engine = nullptr;
    isoline_component_t* component = nullptr;
    isoline_component_linker_t* linker = nullptr;
    isoline_component_store_options_t* options = nullptr;
    isoline_component_store_t* store = nullptr;
    isoline_component_instance_t* instance = nullptr;
    isoline_component_func_t* hostFunc = nullptr;
    isoline_component_func_t* probeFunc = nullptr;
};

/// A host body that keeps its completion in @p kept.
auto keeping(Completion& kept)
{
    return [&kept](componentApi::HostComponentContext&,
                   isoline::component::canonical::Values,
                   Completion completion) {
        kept = std::move(completion);
        return HostResult {};
    };
}

/// The threads of the process; 0 where the platform does not say.
auto threadCount() -> std::size_t
{
#ifdef __APPLE__
    auto* threads = thread_act_array_t {};
    auto count = mach_msg_type_number_t { 0 };
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS)
        return 0;
    for (auto const index: std::views::iota(mach_msg_type_number_t { 0 }, count))
        mach_port_deallocate(mach_task_self(), threads[index]);
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), sizeof(*threads) * count);
    return count;
#else
    #ifdef __linux__
    return static_cast<std::size_t>(std::ranges::distance(
        std::filesystem::directory_iterator { "/proc/self/task" }, std::filesystem::directory_iterator {}));
    #else
    return 0;
    #endif
#endif
}

#ifndef _WIN32
/// The interrupt handle SIGALRM raises; a signal handler reaches nothing else.
std::atomic<isoline_interrupt_handle_t*> alarmHandle { nullptr };

extern "C" void raiseInterruptOnAlarm(int /*signal*/)
{
    interruptingFromSignal = true;
    isoline_interrupt_handle_interrupt(alarmHandle.load());
    interruptingFromSignal = false;
}

/// This thread's CPU time.
auto threadCpuTime() -> std::chrono::nanoseconds
{
    auto now = timespec {};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return std::chrono::seconds { now.tv_sec } + std::chrono::nanoseconds { now.tv_nsec };
}
#endif

} // namespace

TEST_CASE("asyncCall.completesThroughRunUntil", "[c-api][component]")
{
    auto rig = Rig {};
    rig.host = [](componentApi::HostComponentContext&,
                  isoline::component::canonical::Values const& args,
                  Completion const& completion) {
        auto const x = static_cast<uint32_t>(args.root(0).scalarBits());
        completion->resolve(returning(x * 2));
        return HostResult {};
    };
    auto* const call = rig.callHost(21);
    auto outcome = isoline_run_outcome_t { 0xFF };
    REQUIRE(isoline_component_store_run_until(rig.store, call, 1'000'000'000, &outcome) == nullptr);
    CHECK(outcome == ISOLINE_RUN_DONE);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RETURNED);
    CHECK(Rig::resultOf(call) == 42);
    // Taken once: a second take is refused, the call resolved.
    auto* results = static_cast<isoline_component_values_t*>(nullptr);
    CHECK(codeOf(isoline_call_take_results(call, &results, nullptr)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_call_delete(call);
}

TEST_CASE("asyncCall.tickReportsAwaitingHost", "[c-api][component]")
{
    auto rig = Rig {};
    auto result = isoline_tick_result_t { 0xFF };
    REQUIRE(isoline_component_store_tick(rig.store, &result) == nullptr);
    CHECK(result == ISOLINE_TICK_IDLE);
    auto kept = Completion {};
    rig.host = keeping(kept);
    auto* const call = rig.callHost(1);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RUNNING);
    REQUIRE(isoline_component_store_tick(rig.store, &result) == nullptr);
    CHECK(result == ISOLINE_TICK_AWAITING_HOST);
    kept->resolve(returning(5));
    kept.reset();
    REQUIRE(isoline_component_store_tick(rig.store, &result) == nullptr);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RETURNED);
    CHECK(Rig::resultOf(call) == 5);
    isoline_call_delete(call);
}

TEST_CASE("asyncCall.runUntilTimesOut", "[c-api][component]")
{
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = keeping(kept);
    auto* const call = rig.callHost(1);
    auto outcome = isoline_run_outcome_t { 0xFF };
#ifndef _WIN32
    auto const cpuBefore = threadCpuTime();
#endif
    auto const began = std::chrono::steady_clock::now();
    REQUIRE(isoline_component_store_run_until(rig.store, call, 20'000'000, &outcome) == nullptr);
    auto const took = std::chrono::steady_clock::now() - began;
    CHECK(outcome == ISOLINE_RUN_TIMED_OUT);
    CHECK(took >= std::chrono::milliseconds { 20 });
    CHECK(took < std::chrono::milliseconds { 200 });
#ifndef _WIN32
    // It parked, rather than spun: a busy loop would have spent the 20 ms on this thread.
    CHECK(threadCpuTime() - cpuBefore < std::chrono::milliseconds { 10 });
#endif
    // The call runs on, and the store is live.
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RUNNING);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LIVE);
    // No time at all runs what is ready and returns.
    REQUIRE(isoline_component_store_run_until(rig.store, call, 0, &outcome) == nullptr);
    CHECK(outcome == ISOLINE_RUN_TIMED_OUT);
    kept->resolve(returning(3));
    kept.reset();
    REQUIRE(isoline_component_store_run_until(rig.store, call, 0, &outcome) == nullptr);
    CHECK(outcome == ISOLINE_RUN_DONE);
    isoline_call_delete(call);
}

TEST_CASE("asyncCall.wakeCallbackFromOtherThread", "[c-api][component][threading]")
{
    auto rig = Rig { WithWake::Yes };
    auto kept = Completion {};
    rig.host = keeping(kept);
    auto* const call = rig.callHost(1);
    auto const seen = rig.wakes.wakes();
    {
        auto const settling = JoiningThread { [&kept] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
            kept->resolve(returning(9));
        } };
        // The embedder's event loop waits on its own primitive, which the wake callback signals.
        REQUIRE(rig.wakes.waitPast(seen));
    }
    kept.reset();
    auto outcome = isoline_run_outcome_t { 0xFF };
    REQUIRE(isoline_component_store_run_until(rig.store, call, 0, &outcome) == nullptr);
    CHECK(outcome == ISOLINE_RUN_DONE);
    CHECK(Rig::resultOf(call) == 9);
    isoline_call_delete(call);
}

TEST_CASE("asyncCall.wakeFinalizerAfterLastWake", "[c-api][component]")
{
    // The wakes live on the heap and end in their finalizer: a wake after it would be a use after free.
    auto wakes = std::make_unique<Wakes>();
    auto* const raw = wakes.release();
    auto engine = wasm_engine_new();
    auto* options = static_cast<isoline_component_store_options_t*>(nullptr);
    REQUIRE(isoline_component_store_options_new(&options) == nullptr);
    REQUIRE(isoline_component_store_options_set_wake_callback(options,
                                                              wake,
                                                              raw,
                                                              [](void* context) {
                                                                  finalizeWakes(context);
                                                                  delete static_cast<Wakes*>(context);
                                                              })
            == nullptr);
    auto* store = static_cast<isoline_component_store_t*>(nullptr);
    REQUIRE(isoline_component_store_new(engine, options, &store) == nullptr);
    // The options and the store each hold the callback: it is finalized once both are gone.
    isoline_component_store_options_delete(options);
    auto result = isoline_tick_result_t { 0xFF };
    REQUIRE(isoline_component_store_tick(store, &result) == nullptr);
    isoline_component_store_delete(store);
    wasm_engine_delete(engine);

    // A second callback replaces the first, which is finalized at once.
    auto replaced = Wakes {};
    auto replacing = Wakes {};
    REQUIRE(isoline_component_store_options_new(&options) == nullptr);
    REQUIRE(isoline_component_store_options_set_wake_callback(options, wake, &replaced, finalizeWakes)
            == nullptr);
    REQUIRE(isoline_component_store_options_set_wake_callback(options, wake, &replacing, finalizeWakes)
            == nullptr);
    CHECK(replaced.finalized == 1);
    CHECK(replacing.finalized == 0);
    isoline_component_store_options_delete(options);
    CHECK(replacing.finalized == 1);
}

TEST_CASE("asyncCall.wakeFinalizerRunsOnceStoreGoneWithCallPending", "[c-api][component]")
{
    auto finalized = 0;
    auto kept = Completion {};
    {
        auto rig = Rig { WithWake::Yes };
        rig.host = keeping(kept);
        auto* const call = rig.callHost(1);
        isoline_component_store_options_delete(rig.options);
        rig.options = nullptr;
        isoline_component_store_delete(rig.store);
        rig.store = nullptr;
        CHECK(rig.wakes.finalized == 1);
        auto const wakesThen = rig.wakes.wakes();
        // A completion after the store is gone wakes nobody.
        kept->resolve(returning(1));
        CHECK(rig.wakes.wakes() == wakesThen);
        CHECK(isoline_call_state(call) == ISOLINE_CALL_FAILED);
        isoline_call_delete(call);
        finalized = rig.wakes.finalized;
    }
    CHECK(finalized == 1);
}

TEST_CASE("asyncCall.interruptEndsRunUntil", "[c-api][component][threading]")
{
    auto rig = Rig { WithWake::Yes };
    auto kept = Completion {};
    rig.host = keeping(kept);
    auto* const call = rig.callHost(1);
    auto* const handle = isoline_component_store_interrupt_handle(rig.store);
    REQUIRE(handle != nullptr);
    auto outcome = isoline_run_outcome_t { 0xFF };
    {
        auto const interrupting = JoiningThread { [handle] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 20 });
            isoline_interrupt_handle_interrupt(handle);
        } };
        auto* const error = isoline_component_store_run_until(rig.store, call, 10'000'000'000, &outcome);
        CHECK(trapFailureOf(error) == ISOLINE_CALL_FAILURE_INTERRUPTED);
    }
    // The interrupt ended the park and ran no embedder code: the wake callback was not called from it (the
    // lockdown that followed, on the store's thread, may wake).
    CHECK(rig.wakes.foreign == 0);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LOCKED_DOWN);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_FAILED);
    isoline_interrupt_handle_delete(handle);
    isoline_call_delete(call);
}

#ifndef _WIN32
TEST_CASE("asyncCall.interruptFromSignalEndsRunUntil", "[c-api][component][threading]")
{
    auto rig = Rig { WithWake::Yes };
    auto kept = Completion {};
    rig.host = keeping(kept);
    auto* const call = rig.callHost(1);
    alarmHandle = isoline_component_store_interrupt_handle(rig.store);
    REQUIRE(alarmHandle.load() != nullptr);
    auto const previous = std::signal(SIGALRM, raiseInterruptOnAlarm);
    auto timer = itimerval {};
    timer.it_value.tv_usec = 20'000;
    REQUIRE(setitimer(ITIMER_REAL, &timer, nullptr) == 0);
    auto outcome = isoline_run_outcome_t { 0xFF };
    auto* const error = isoline_component_store_run_until(rig.store, call, 10'000'000'000, &outcome);
    std::signal(SIGALRM, previous);
    CHECK(trapFailureOf(error) == ISOLINE_CALL_FAILURE_INTERRUPTED);
    CHECK(rig.wakes.foreign == 0);
    isoline_interrupt_handle_delete(alarmHandle.exchange(nullptr));
    isoline_call_delete(call);
}
#endif

TEST_CASE("asyncCall.cancelResolvesCancelled", "[c-api][component]")
{
    auto rig = Rig {};
    auto cancelledOn = std::thread::id {};
    rig.host = [&](componentApi::HostComponentContext&,
                   isoline::component::canonical::Values const&,
                   Completion const& completion) {
        auto* const answer = completion.get();
        completion->onCancel([&cancelledOn, answer, completion] {
            cancelledOn = std::this_thread::get_id();
            answer->cancelled();
        });
        return HostResult {};
    };
    auto* const call = rig.callHost(1);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RUNNING);
    REQUIRE(isoline_call_cancel(call) == nullptr);
    CHECK(cancelledOn == std::this_thread::get_id());
    CHECK(isoline_call_state(call) == ISOLINE_CALL_CANCELLED);
    auto* results = static_cast<isoline_component_values_t*>(nullptr);
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    REQUIRE(isoline_call_take_results(call, &results, &trap) == nullptr);
    CHECK(results == nullptr);
    REQUIRE(trap != nullptr);
    CHECK(isoline_trap_failure(trap) == ISOLINE_CALL_FAILURE_CANCELLED);
    wasm_trap_delete(trap);
    // Resolved: a second cancel is nothing to do.
    CHECK(isoline_call_cancel(call) == nullptr);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LIVE);
    isoline_call_delete(call);
}

TEST_CASE("asyncCall.deleteLetsGo", "[c-api][component]")
{
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = keeping(kept);
    isoline_call_delete(rig.callHost(1));
    // The call runs on, and nobody takes what it resolves with: its results are never built.
    auto built = false;
    kept->resolve([&built](isoline::component::canonical::ValueBuilder& results) -> HostResult {
        built = true;
        results.scalar(1);
        return {};
    });
    kept.reset();
    auto result = isoline_tick_result_t { 0xFF };
    REQUIRE(isoline_component_store_tick(rig.store, &result) == nullptr);
    CHECK_FALSE(built);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LIVE);
}

TEST_CASE("asyncCall.handleAfterStoreDeleteRefused", "[c-api][component]")
{
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = keeping(kept);
    auto* const call = rig.callHost(1);
    isoline_component_store_delete(rig.store);
    rig.store = nullptr;
    CHECK(isoline_call_state(call) == ISOLINE_CALL_FAILED);
    auto* results = static_cast<isoline_component_values_t*>(nullptr);
    CHECK(codeOf(isoline_call_take_results(call, &results, nullptr)) == ISOLINE_ERROR_STORE_DELETED);
    CHECK(codeOf(isoline_call_cancel(call)) == ISOLINE_ERROR_STORE_DELETED);
    // A completion settled after the store is gone does nothing.
    kept->resolve(returning(1));
    kept.reset();
    isoline_call_delete(call);
}

TEST_CASE("asyncCall.storeDeletedInsideCallbackWithCallsPending", "[c-api][component]")
{
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = keeping(kept);
    auto* const call = rig.callHost(1);
    // A host function deletes its store while a call is pending: the store ends once the outermost call
    // returns, and the call then ends with it.
    rig.probe = [&] {
        isoline_component_store_delete(rig.store);
    };
    rig.callProbe();
    rig.store = nullptr;
    CHECK(isoline_call_state(call) == ISOLINE_CALL_FAILED);
    auto* results = static_cast<isoline_component_values_t*>(nullptr);
    CHECK(codeOf(isoline_call_take_results(call, &results, nullptr)) == ISOLINE_ERROR_STORE_DELETED);
    kept.reset();
    isoline_call_delete(call);
}

TEST_CASE("asyncCall.tickInsideHostRefused", "[c-api][component]")
{
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = keeping(kept);
    auto* const call = rig.callHost(1);
    auto ticked = isoline_error_code_t { 0 };
    auto ranUntil = isoline_error_code_t { 0 };
    auto nested = static_cast<isoline_call_t*>(nullptr);
    rig.probe = [&] {
        auto result = isoline_tick_result_t { 0 };
        ticked = codeOf(isoline_component_store_tick(rig.store, &result));
        auto outcome = isoline_run_outcome_t { 0 };
        ranUntil = codeOf(isoline_component_store_run_until(rig.store, call, 0, &outcome));
        // An async call, its state and its deletion are allowed: the outer loop runs it on.
        nested = rig.callHost(2);
        CHECK(isoline_call_state(nested) == ISOLINE_CALL_RUNNING);
    };
    rig.callProbe();
    CHECK(ticked == ISOLINE_ERROR_REENTRANT_CALL);
    CHECK(ranUntil == ISOLINE_ERROR_REENTRANT_CALL);
    CHECK(isoline_component_store_lockdown_state(rig.store) == ISOLINE_STORE_LIVE);
    REQUIRE(nested != nullptr);
    isoline_call_delete(nested);
    kept.reset();
    isoline_call_delete(call);
}

TEST_CASE("asyncCall.foreignCallRefused", "[c-api][component]")
{
    auto rig = Rig {};
    auto other = Rig {};
    auto kept = Completion {};
    rig.host = keeping(kept);
    auto* const call = rig.callHost(1);
    auto outcome = isoline_run_outcome_t { 0 };
    CHECK(codeOf(isoline_component_store_run_until(other.store, call, 0, &outcome))
          == ISOLINE_ERROR_FOREIGN_STORE);
    kept.reset();
    isoline_call_delete(call);
}

TEST_CASE("asyncCall.createsNoThread", "[c-api][component]")
{
    auto const before = threadCount();
    {
        auto rig = Rig { WithWake::Yes };
        auto kept = Completion {};
        rig.host = keeping(kept);
        auto* const call = rig.callHost(1);
        auto outcome = isoline_run_outcome_t { 0 };
        REQUIRE(isoline_component_store_run_until(rig.store, call, 1'000'000, &outcome) == nullptr);
        CHECK(threadCount() == before);
        kept.reset();
        isoline_call_delete(call);
    }
    CHECK(threadCount() == before);
}
