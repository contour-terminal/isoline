// SPDX-License-Identifier: Apache-2.0
//
// wasi.h (plan P17b Task 10): grants, options and the WASI host, its stores driven on its own loop.
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <random>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/c/detail/Wasi.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/testing/JoiningThread.hpp>
#include <isoline/wasi/testing/CliGuest.hpp>

#ifdef __APPLE__
    #include <mach/mach.h>
#endif

using isoline::testing::JoiningThread;

namespace
{

constexpr auto Second = uint64_t { 1'000'000'000 };

/// The text of the test component @p name (tests/c/data/components/), read through the platform's file system
/// rather than an iostream: GCC 14's release build reports a potential null dereference inside
/// std::istreambuf_iterator (-Werror=null-dereference).
auto componentText(std::string_view name) -> std::string
{
    auto text = core::platform::NativeFileSystem::instance().readFile(
        std::filesystem::path { ISOLINE_C_TEST_COMPONENTS } / name);
    REQUIRE(text.has_value());
    return std::move(*text);
}

/// The process's threads; 0 where the platform cannot tell.
auto threadCount() -> std::size_t
{
#ifdef __APPLE__
    auto* threads = thread_act_array_t {};
    auto count = mach_msg_type_number_t {};
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS)
        return 0;
    for (auto const index: std::views::iota(mach_msg_type_number_t { 0 }, count))
        mach_port_deallocate(mach_task_self(), threads[index]);
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), sizeof(thread_t) * count);
    return count;
#elifdef __linux__
    return static_cast<std::size_t>(std::ranges::distance(
        std::filesystem::directory_iterator { "/proc/self/task" }, std::filesystem::directory_iterator {}));
#else
    return 0;
#endif
}

/// The process's threads once no thread a test before ended is still going: two looks 20 ms apart agree.
auto settledThreadCount() -> std::size_t
{
    auto count = threadCount();
    for (auto const attempt: std::views::iota(0, 100))
    {
        static_cast<void>(attempt);
        std::this_thread::sleep_for(std::chrono::milliseconds { 20 });
        auto const again = threadCount();
        if (again == count)
            break;
        count = again;
    }
    return count;
}

/// What the test's standard stream callbacks see and answer.
struct Stdio
{
    std::mutex mutex;
    std::string output;
    std::string error;
    std::vector<isoline_stdio_read_t> answers; ///< What the next reads answer, in order; END after.
    std::string data;                          ///< What a DATA answer gives.
    std::function<void()> onWrite;             ///< Runs inside each write; none when empty.
    std::thread::id readerThread;
    bool isFinalized = false;
};

auto ISOLINE_CALL readInput(void* context, uint8_t* buffer, size_t capacity, size_t* outLength)
    -> isoline_stdio_read_t
{
    auto& stdio = *static_cast<Stdio*>(context);
    stdio.readerThread = std::this_thread::get_id();
    if (stdio.answers.empty())
        return ISOLINE_STDIO_READ_END;
    auto const answer = stdio.answers.front();
    stdio.answers.erase(stdio.answers.begin());
    if (answer == ISOLINE_STDIO_READ_DATA)
    {
        auto const length = std::min(capacity, stdio.data.size());
        std::ranges::copy(stdio.data.substr(0, length), reinterpret_cast<char*>(buffer));
        *outLength = length;
    }
    return answer;
}

void ISOLINE_CALL writeOutput(void* context,
                              isoline_stdio_stream_t stream,
                              uint8_t const* bytes,
                              size_t length)
{
    auto& stdio = *static_cast<Stdio*>(context);
    {
        auto const lock = std::scoped_lock { stdio.mutex };
        (stream == ISOLINE_STDIO_OUTPUT ? stdio.output : stdio.error)
            .append(reinterpret_cast<char const*>(bytes), length);
    }
    if (stdio.onWrite)
        stdio.onWrite();
}

void ISOLINE_CALL finalizeStdio(void* context)
{
    static_cast<Stdio*>(context)->isFinalized = true;
}

/// Options whose standard streams are the test's callbacks.
auto callbackOptions(Stdio& stdio) -> isoline_wasi_options_t*
{
    auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
    REQUIRE(isoline_wasi_options_new(&options) == nullptr);
    for (auto const stream: { ISOLINE_STDIO_INPUT, ISOLINE_STDIO_OUTPUT, ISOLINE_STDIO_ERROR })
        REQUIRE(isoline_wasi_options_set_stdio_mode(
                    options, static_cast<isoline_stdio_stream_t>(stream), ISOLINE_STDIO_CALLBACK)
                == nullptr);
    REQUIRE(isoline_wasi_options_set_stdio_callbacks(options, readInput, writeOutput, &stdio, finalizeStdio)
            == nullptr);
    return options;
}

/// The code of @p error, which is freed; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = error == nullptr ? isoline_error_code_t { 0 } : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// The message of @p error, which is freed.
auto messageOf(isoline_error_t* error) -> std::string
{
    REQUIRE(error != nullptr);
    auto text = std::string { isoline_error_message(error), isoline_error_message_length(error) };
    isoline_error_delete(error);
    return text;
}

/// A component of @p text instantiated in a WASI store of a host of @p options.
struct WasiRig
{
    explicit WasiRig(std::string const& text,
                     isoline_wasi_options_t* options = nullptr,
                     isoline_wasi_grants_t* grants = nullptr):
        engine { wasm_engine_new() }
    {
        auto const bytes = isoline::component::runtime::testing::componentOfText(text);
        REQUIRE(isoline_component_options_new(&componentOptions) == nullptr);
        for (auto const feature: { ISOLINE_COMPONENT_FEATURE_ASYNC,
                                   ISOLINE_COMPONENT_FEATURE_MAP,
                                   ISOLINE_COMPONENT_FEATURE_IMPLEMENTS,
                                   ISOLINE_COMPONENT_FEATURE_MORE_ASYNC_BUILTINS,
                                   ISOLINE_COMPONENT_FEATURE_STACKFUL_ASYNC,
                                   ISOLINE_COMPONENT_FEATURE_ERROR_CONTEXT })
            REQUIRE(isoline_component_options_set_feature(componentOptions, feature, ISOLINE_FEATURE_ENABLED)
                    == nullptr);
        auto* const loaded = isoline_component_new(engine,
                                                   componentOptions,
                                                   reinterpret_cast<uint8_t const*>(bytes.data()),
                                                   bytes.size(),
                                                   &component);
        INFO((loaded == nullptr ? std::string {} : std::string { isoline_error_message(loaded) }));
        REQUIRE(loaded == nullptr);
        REQUIRE(isoline_wasi_host_new(options, &host) == nullptr);
        REQUIRE(isoline_component_linker_new(componentOptions, &linker) == nullptr);
        REQUIRE(isoline_wasi_host_define(host, linker) == nullptr);
        REQUIRE(isoline_component_store_new_wasi(engine, nullptr, host, grants, &store) == nullptr);
        REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
    }
    WasiRig(WasiRig const&) = delete;
    WasiRig(WasiRig&&) = delete;
    WasiRig& operator=(WasiRig const&) = delete;
    WasiRig& operator=(WasiRig&&) = delete;
    ~WasiRig()
    {
        for (auto* func: funcs)
            isoline_component_func_delete(func);
        isoline_component_instance_delete(instance);
        isoline_component_store_delete(store);
        isoline_component_linker_delete(linker);
        isoline_wasi_host_delete(host);
        isoline_component_delete(component);
        isoline_component_options_delete(componentOptions);
        wasm_engine_delete(engine);
    }

    /// Starts the export at @p path with the u32 @p arguments.
    auto start(std::string_view path, std::vector<uint32_t> const& arguments = {}) -> isoline_call_t*
    {
        return start(path, [&arguments](isoline_component_value_builder_t* builder) {
            for (auto const argument: arguments)
                REQUIRE(isoline_component_value_builder_scalar(builder, argument) == nullptr);
        });
    }

    /// Starts the export at @p path with the arguments @p build gives its builder.
    auto start(std::string_view path, std::function<void(isoline_component_value_builder_t*)> const& build)
        -> isoline_call_t*
    {
        auto* func = static_cast<isoline_component_func_t*>(nullptr);
        REQUIRE(isoline_component_instance_func(instance, path.data(), path.size(), &func) == nullptr);
        funcs.push_back(func);
        auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
        REQUIRE(isoline_component_func_arguments(func, &builder) == nullptr);
        build(builder);
        auto* values = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_value_builder_finish(builder, &values) == nullptr);
        isoline_component_value_builder_delete(builder);
        auto* call = static_cast<isoline_call_t*>(nullptr);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        REQUIRE(isoline_component_func_call_async(func, values, &call, &trap) == nullptr);
        REQUIRE(trap == nullptr);
        isoline_component_values_delete(values);
        return call;
    }

    /// Runs @p call to its end on the host's loop.
    auto run(isoline_call_t const* call, uint64_t timeout = 10 * Second) const -> isoline_run_outcome_t
    {
        auto outcome = isoline_run_outcome_t { ISOLINE_RUN_IDLE };
        REQUIRE(isoline_wasi_host_run_until(host, store, call, timeout, &outcome) == nullptr);
        return outcome;
    }

    /// Starts the export at @p path, without arguments, and runs it to its end; the call is deleted.
    /// @return How the run ended.
    auto runToEnd(std::string_view path) -> isoline_run_outcome_t
    {
        auto* call = start(path);
        auto const outcome = run(call);
        isoline_call_delete(call);
        return outcome;
    }

    /// The u32 @p call returned; it is deleted.
    static auto u32Of(isoline_call_t* call) -> uint32_t
    {
        REQUIRE(isoline_call_state(call) == ISOLINE_CALL_RETURNED);
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        REQUIRE(isoline_call_take_results(call, &results, &trap) == nullptr);
        auto root = isoline_component_value_t {};
        REQUIRE(isoline_component_values_root(results, 0, &root) == nullptr);
        auto const value = static_cast<uint32_t>(isoline_component_value_scalar_bits(results, root));
        isoline_component_values_delete(results);
        isoline_call_delete(call);
        return value;
    }

    wasm_engine_t* engine;
    isoline_component_options_t* componentOptions = nullptr;
    isoline_component_t* component = nullptr;
    isoline_wasi_host_t* host = nullptr;
    isoline_component_linker_t* linker = nullptr;
    isoline_component_store_t* store = nullptr;
    isoline_component_instance_t* instance = nullptr;
    std::vector<isoline_component_func_t*> funcs;
};

constexpr auto RunExport = std::string_view { "wasi:cli/run@0.3.2#run" };

} // namespace

TEST_CASE("wasi.defaultGrantsAreSpec13", "[c-api][wasi]")
{
    auto* grants = static_cast<isoline_wasi_grants_t*>(nullptr);
    REQUIRE(isoline_wasi_grants_new(&grants) == nullptr);
    CHECK(grants->grants.arguments.empty());
    CHECK(grants->grants.environment.empty());
    CHECK(grants->grants.directories.empty());
    CHECK_FALSE(grants->grants.initialWorkingDirectory.has_value());
    isoline_wasi_grants_delete(grants);

    auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
    REQUIRE(isoline_wasi_options_new(&options) == nullptr);
    CHECK(options->limits.maxArgumentBytes == isoline::wasi::WasiLimits {}.maxArgumentBytes);
    CHECK(options->blockingThreads == isoline::wasi::DefaultBlockingThreads);
    CHECK(std::ranges::all_of(options->stdio, [](auto mode) { return mode == ISOLINE_STDIO_NULL; }));
    isoline_wasi_options_delete(options);

    // A host of the defaults runs a command, its standard output going nowhere.
    auto rig = WasiRig { componentText("command-hello.wat") };
    auto* call = rig.start(RunExport);
    CHECK(rig.run(call) == ISOLINE_RUN_DONE);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RETURNED);
    isoline_call_delete(call);
}

TEST_CASE("wasi.stdoutCallbackReceivesBytes", "[c-api][wasi]")
{
    auto stdio = Stdio {};
    auto* options = callbackOptions(stdio);
    {
        auto rig = WasiRig { componentText("command-hello.wat"), options };
        auto* call = rig.start(RunExport);
        CHECK(rig.run(call) == ISOLINE_RUN_DONE);
        CHECK(isoline_call_state(call) == ISOLINE_CALL_RETURNED);
        isoline_call_delete(call);
        CHECK(stdio.output == "hello\n");
        CHECK(stdio.error.empty());
    }
    CHECK_FALSE(stdio.isFinalized); // the options still hold the callbacks
    isoline_wasi_options_delete(options);
    CHECK(stdio.isFinalized);
}

TEST_CASE("wasi.stdinWouldBlockThenReady", "[c-api][wasi][threading]")
{
    auto stdio = Stdio {};
    stdio.answers = { ISOLINE_STDIO_READ_WOULD_BLOCK, ISOLINE_STDIO_READ_DATA, ISOLINE_STDIO_READ_END };
    stdio.data = "abc";
    auto* options = callbackOptions(stdio);
    auto rig = WasiRig { std::string { isoline::wasi::testing::CliGuest }, options };
    isoline_wasi_options_delete(options);
    REQUIRE(rig.runToEnd("stdin-open") == ISOLINE_RUN_DONE);
    auto* drain = rig.start("stdin-drain", { 64 });
    // The read waits: nothing makes the input ready.
    CHECK(rig.run(drain, 50'000'000) == ISOLINE_RUN_TIMED_OUT);
    CHECK(isoline_call_state(drain) == ISOLINE_CALL_RUNNING);
    {
        auto const ready = JoiningThread { [&] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 20 });
            isoline_wasi_host_input_ready(rig.host);
        } };
        CHECK(rig.run(drain) == ISOLINE_RUN_DONE);
    }
    CHECK(WasiRig::u32Of(drain) == 3);
    CHECK(stdio.readerThread == std::this_thread::get_id());
}

TEST_CASE("wasi.stdinErrorIsStreamError", "[c-api][wasi]")
{
    auto stdio = Stdio {};
    stdio.answers = { ISOLINE_STDIO_READ_ERROR };
    auto* options = callbackOptions(stdio);
    auto rig = WasiRig { std::string { isoline::wasi::testing::CliGuest }, options };
    isoline_wasi_options_delete(options);
    REQUIRE(rig.runToEnd("stdin-open") == ISOLINE_RUN_DONE);
    auto* drain = rig.start("stdin-drain", { 64 });
    REQUIRE(rig.run(drain) == ISOLINE_RUN_DONE);
    CHECK(WasiRig::u32Of(drain) == 0);
    auto* future = rig.start("stdin-future");
    REQUIRE(rig.run(future) == ISOLINE_RUN_DONE);
    CHECK(WasiRig::u32Of(future) == isoline::wasi::testing::futureError(0)); // error-code.io
}

TEST_CASE("wasi.preopenMissingIsSetupError", "[c-api][wasi]")
{
    auto* grants = static_cast<isoline_wasi_grants_t*>(nullptr);
    REQUIRE(isoline_wasi_grants_new(&grants) == nullptr);
    auto const missing = (std::filesystem::temp_directory_path() / "isoline-c-wasi-missing-preopen").string();
    REQUIRE(isoline_wasi_grants_add_directory(
                grants, missing.data(), missing.size(), "/data", 5, ISOLINE_DIRECTORY_READ_ONLY)
            == nullptr);
    auto* engine = wasm_engine_new();
    auto* host = static_cast<isoline_wasi_host_t*>(nullptr);
    REQUIRE(isoline_wasi_host_new(nullptr, &host) == nullptr);
    auto* store = static_cast<isoline_component_store_t*>(nullptr);
    auto* const error = isoline_component_store_new_wasi(engine, nullptr, host, grants, &store);
    REQUIRE(error != nullptr);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_WASI_SETUP);
    auto const message = messageOf(error);
    CHECK(message.contains("cannot open the granted directory"));
    CHECK(message.contains("isoline-c-wasi-missing-preopen"));
    CHECK(store == nullptr);
    isoline_wasi_host_delete(host);
    wasm_engine_delete(engine);
    isoline_wasi_grants_delete(grants);
}

TEST_CASE("wasi.argumentsTooLargeRefused", "[c-api][wasi]")
{
    auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
    REQUIRE(isoline_wasi_options_new(&options) == nullptr);
    REQUIRE(isoline_wasi_options_set_limit(options, ISOLINE_WASI_LIMIT_ARGUMENT_BYTES, 1024) == nullptr);
    auto* grants = static_cast<isoline_wasi_grants_t*>(nullptr);
    REQUIRE(isoline_wasi_grants_new(&grants) == nullptr);
    auto const argument = std::string(2048, 'a');
    REQUIRE(isoline_wasi_grants_add_argument(grants, argument.data(), argument.size()) == nullptr);
    auto* engine = wasm_engine_new();
    auto* host = static_cast<isoline_wasi_host_t*>(nullptr);
    REQUIRE(isoline_wasi_host_new(options, &host) == nullptr);
    auto* store = static_cast<isoline_component_store_t*>(nullptr);
    CHECK(codeOf(isoline_component_store_new_wasi(engine, nullptr, host, grants, &store))
          == ISOLINE_ERROR_WASI_SETUP);
    isoline_wasi_host_delete(host);
    wasm_engine_delete(engine);
    isoline_wasi_grants_delete(grants);
    isoline_wasi_options_delete(options);
}

TEST_CASE("wasi.everyLimitRowSettable", "[c-api][wasi]")
{
    auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
    REQUIRE(isoline_wasi_options_new(&options) == nullptr);
    for (auto const& row: isoline::c::detail::CWasiLimitRows)
    {
        CAPTURE(row.key);
        CHECK(isoline_wasi_options_set_limit(options, row.key, row.minimum + 1) == nullptr);
        CHECK(row.get(*options) == row.minimum + 1);
        CHECK(codeOf(isoline_wasi_options_set_limit(options, row.key, row.maximum)) == 0);
        if (row.maximum < UINT64_MAX)
            CHECK(codeOf(isoline_wasi_options_set_limit(options, row.key, row.maximum + 1))
                  == ISOLINE_ERROR_INVALID_ARGUMENT);
    }
    CHECK(codeOf(isoline_wasi_options_set_limit(options, 0, 1)) == ISOLINE_ERROR_UNKNOWN_OPTION);
    CHECK(codeOf(isoline_wasi_options_set_limit(
              options, static_cast<isoline_wasi_limit_t>(isoline::c::detail::CWasiLimitRows.size() + 1), 1))
          == ISOLINE_ERROR_UNKNOWN_OPTION);
    isoline_wasi_options_delete(options);
}

TEST_CASE("wasi.blockingPoolSized", "[c-api][wasi]")
{
    auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
    REQUIRE(isoline_wasi_options_new(&options) == nullptr);
    CHECK(codeOf(isoline_wasi_options_set_limit(options, ISOLINE_WASI_LIMIT_BLOCKING_THREADS, 1))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    REQUIRE(isoline_wasi_options_set_limit(options, ISOLINE_WASI_LIMIT_BLOCKING_THREADS, 3) == nullptr);
    auto const before = settledThreadCount();
    auto* host = static_cast<isoline_wasi_host_t*>(nullptr);
    REQUIRE(isoline_wasi_host_new(options, &host) == nullptr);
    if (before != 0)
        CHECK(settledThreadCount() == before + 3);
    isoline_wasi_host_delete(host);
    if (before != 0)
        CHECK(settledThreadCount() == before);
    isoline_wasi_options_delete(options);
}

namespace
{

/// The embedder's executor: one thread running what is submitted, in order.
struct Executor
{
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<isoline_blocking_work_t*> queue;
    std::atomic<int> submits { 0 };
    std::atomic<int> runs { 0 };
    bool isStopping = false;
    bool isFinalized = false;
    JoiningThread thread { [this] {
        auto lock = std::unique_lock { mutex };
        while (true)
        {
            changed.wait(lock, [this] { return isStopping || !queue.empty(); });
            if (queue.empty())
                return;
            auto* work = queue.front();
            queue.erase(queue.begin());
            lock.unlock();
            // Counted before it runs: the work's completion may let the store finish, and the test check,
            // before this thread gets past isoline_blocking_work_run(); work left queued is still never
            // counted.
            ++runs;
            isoline_blocking_work_run(work);
            lock.lock();
        }
    } };

    Executor() = default;
    Executor(Executor const&) = delete;
    Executor(Executor&&) = delete;
    Executor& operator=(Executor const&) = delete;
    Executor& operator=(Executor&&) = delete;
    ~Executor()
    {
        {
            auto const lock = std::scoped_lock { mutex };
            isStopping = true;
        }
        changed.notify_all();
    }

    static void ISOLINE_CALL submit(void* context, isoline_blocking_work_t* work)
    {
        auto& executor = *static_cast<Executor*>(context);
        ++executor.submits;
        {
            auto const lock = std::scoped_lock { executor.mutex };
            executor.queue.push_back(work);
        }
        executor.changed.notify_all();
    }

    /// Waits, at most @p limit, until the thread has taken every piece of work submitted: the host's end may
    /// run work itself (wasi.h), and what it took stays queued here until this thread passes it to a no-op
    /// run.
    void waitDrained(std::chrono::milliseconds limit)
    {
        auto const deadline = std::chrono::steady_clock::now() + limit;
        while (std::chrono::steady_clock::now() < deadline)
        {
            {
                auto const lock = std::scoped_lock { mutex };
                if (queue.empty() && runs.load() == submits.load())
                    return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
        }
    }

    static void ISOLINE_CALL finalize(void* context) { static_cast<Executor*>(context)->isFinalized = true; }
};

} // namespace

TEST_CASE("wasi.embedderExecutorReplacesPool", "[c-api][wasi][threading]")
{
    auto executor = Executor {};
    auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
    REQUIRE(isoline_wasi_options_new(&options) == nullptr);
    REQUIRE(
        isoline_wasi_options_set_blocking_executor(options, Executor::submit, &executor, Executor::finalize)
        == nullptr);
    auto const directory = std::filesystem::temp_directory_path();
    auto* grants = static_cast<isoline_wasi_grants_t*>(nullptr);
    REQUIRE(isoline_wasi_grants_new(&grants) == nullptr);
    REQUIRE(isoline_wasi_grants_add_directory(grants,
                                              directory.string().data(),
                                              directory.string().size(),
                                              "/tmp",
                                              4,
                                              ISOLINE_DIRECTORY_READ_ONLY)
            == nullptr);
    auto const before = settledThreadCount();
    {
        auto rig = WasiRig { componentText("command-hello.wat"), options, grants };
        if (before != 0)
            CHECK(settledThreadCount() == before); // no pool
        CHECK(executor.submits.load() > 0);        // the preopen opened on the embedder's executor
        auto* call = rig.start(RunExport);
        CHECK(rig.run(call) == ISOLINE_RUN_DONE);
        CHECK(isoline_call_state(call) == ISOLINE_CALL_RETURNED);
        isoline_call_delete(call);
    }
    executor.waitDrained(std::chrono::seconds { 10 });
    CHECK(executor.runs.load() == executor.submits.load());
    isoline_wasi_grants_delete(grants);
    CHECK_FALSE(executor.isFinalized);
    isoline_wasi_options_delete(options);
    CHECK(executor.isFinalized);
}

TEST_CASE("wasi.storeRunUntilRefused", "[c-api][wasi]")
{
    auto rig = WasiRig { componentText("command-hello.wat") };
    auto* call = rig.start(RunExport);
    auto outcome = isoline_run_outcome_t {};
    CHECK(codeOf(isoline_component_store_run_until(rig.store, call, 0, &outcome))
          == ISOLINE_ERROR_WASI_SETUP);
    CHECK(rig.run(call) == ISOLINE_RUN_DONE);
    isoline_call_delete(call);

    // A store of another host, or of none.
    auto* other = static_cast<isoline_wasi_host_t*>(nullptr);
    REQUIRE(isoline_wasi_host_new(nullptr, &other) == nullptr);
    CHECK(codeOf(isoline_wasi_host_run_until(other, rig.store, call, 0, &outcome))
          == ISOLINE_ERROR_FOREIGN_STORE);
    isoline_wasi_host_delete(other);
}

TEST_CASE("wasi.runUntilSeesAHostCallEnd", "[c-api][wasi]")
{
    // A host function the component exports as it imports it: its call ends with no guest code to resume, in
    // a turn that leaves the store idle.
    auto rig = WasiRig { R"((component
      (import "wasi:clocks/monotonic-clock@0.3.2" (instance $clock
        (export "wait-for" (func async (param "how-long" u64)))))
      (alias export $clock "wait-for" (func $wait-for))
      (export "wait-for" (func $wait-for))
    ))" };
    auto const waitFor = [&rig](uint64_t nanoseconds) {
        return rig.start("wait-for", [nanoseconds](isoline_component_value_builder_t* builder) {
            REQUIRE(isoline_component_value_builder_scalar(builder, nanoseconds) == nullptr);
        });
    };

    SECTION("it returns")
    {
        auto* call = waitFor(Second / 20);
        CHECK(rig.run(call) == ISOLINE_RUN_DONE);
        CHECK(isoline_call_state(call) == ISOLINE_CALL_RETURNED);
        isoline_call_delete(call);
    }

    SECTION("it is cancelled")
    {
        auto* call = waitFor(3600 * Second);
        CHECK(isoline_call_cancel(call) == nullptr);
        CHECK(rig.run(call) == ISOLINE_RUN_DONE);
        CHECK(isoline_call_state(call) == ISOLINE_CALL_CANCELLED);
        isoline_call_delete(call);
    }
}

TEST_CASE("wasi.runUntilSeesAStuckCall", "[c-api][wasi]")
{
    // The guest waits on a set nothing is in, which neither the store nor the host's loop can end: the run
    // says so at once, long before its timeout, and the call goes on waiting.
    auto rig = WasiRig { R"((component
      (core module $memory (memory (export "m") 1))
      (core instance $memory (instantiate $memory))
      (core func $set (canon waitable-set.new))
      (core module $guest
        (import "" "set" (func $set (result i32)))
        (func (export "run") (result i32)
          (i32.or (i32.const 2) (i32.shl (call $set) (i32.const 4))))
        (func (export "callback") (param i32 i32 i32) (result i32) unreachable))
      (core instance $guest (instantiate $guest (with "" (instance (export "set" (func $set))))))
      (func (export "run") async
        (canon lift (core func $guest "run") async (callback (core func $guest "callback"))))
    ))" };
    auto* call = rig.start("run");
    CHECK(rig.run(call, 3600 * Second) == ISOLINE_RUN_IDLE);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RUNNING);
    isoline_call_delete(call);
}

TEST_CASE("wasi.callbackReentrancy", "[c-api][wasi]")
{
    auto stdio = Stdio {};
    auto* options = callbackOptions(stdio);
    auto rig = WasiRig { componentText("command-hello.wat"), options };
    isoline_wasi_options_delete(options);
    auto codes = std::vector<isoline_error_code_t> {};
    auto offThread = isoline_error_code_t { 0 };
    auto* call = rig.start(RunExport);
    stdio.onWrite = [&] {
        auto tick = isoline_tick_result_t {};
        codes.push_back(codeOf(isoline_component_store_tick(rig.store, &tick)));
        auto outcome = isoline_run_outcome_t {};
        codes.push_back(codeOf(isoline_wasi_host_run_until(rig.host, rig.store, call, 0, &outcome)));
        auto* store = static_cast<isoline_component_store_t*>(nullptr);
        codes.push_back(
            codeOf(isoline_component_store_new_wasi(rig.engine, nullptr, rig.host, nullptr, &store)));
        // Another thread, while this one runs the host's loop.
        auto const other = JoiningThread { [&] {
            auto otherTick = isoline_tick_result_t {};
            offThread = codeOf(isoline_component_store_tick(rig.store, &otherTick));
        } };
    };
    CHECK(rig.run(call) == ISOLINE_RUN_DONE);
    isoline_call_delete(call);
    CHECK(codes
          == std::vector<isoline_error_code_t> {
              ISOLINE_ERROR_REENTRANT_CALL, ISOLINE_ERROR_REENTRANT_CALL, ISOLINE_ERROR_REENTRANT_CALL });
    CHECK(offThread == ISOLINE_ERROR_REENTRANT_CALL);
}

TEST_CASE("wasi.storeDeleteInsideCallbackDeferred", "[c-api][wasi]")
{
    auto stdio = Stdio {};
    auto* options = callbackOptions(stdio);
    auto rig = WasiRig { componentText("command-hello.wat"), options };
    isoline_wasi_options_delete(options);
    auto* call = rig.start(RunExport);
    auto* const store = rig.store;
    stdio.onWrite = [&] {
        isoline_component_store_delete(rig.store);
        rig.store = nullptr;
    };
    auto outcome = isoline_run_outcome_t {};
    CHECK(codeOf(isoline_wasi_host_run_until(rig.host, store, call, 10 * Second, &outcome))
          == ISOLINE_ERROR_STORE_DELETED);
    CHECK(stdio.output == "hello\n");
    CHECK(isoline_call_state(call) == ISOLINE_CALL_FAILED);
    isoline_call_delete(call);
}

TEST_CASE("wasi.nullArgumentsRefused", "[c-api][wasi]")
{
    CHECK(codeOf(isoline_wasi_grants_new(nullptr)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_grants_add_argument(nullptr, "a", 1)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_options_new(nullptr)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_options_set_limit(nullptr, 1, 1)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_host_new(nullptr, nullptr)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_host_define(nullptr, nullptr)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    auto* grants = static_cast<isoline_wasi_grants_t*>(nullptr);
    REQUIRE(isoline_wasi_grants_new(&grants) == nullptr);
    CHECK(codeOf(isoline_wasi_grants_add_environment(grants, "A=B", 3, "c", 1))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_grants_add_argument(grants, "\xff", 1)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_grants_add_directory(grants, "/", 1, "/", 1, 7))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_wasi_grants_delete(grants);
    isoline_wasi_host_input_ready(nullptr);
    isoline_blocking_work_run(nullptr);
    isoline_blocking_work_delete(nullptr);
}

namespace
{

// The bits of wasi:filesystem's flags, as they lower.
constexpr auto SymlinkFollow = uint32_t { 1 };       // path-flags
constexpr auto OpenCreate = uint32_t { 1 };          // open-flags
constexpr auto OpenDirectory = uint32_t { 2 };       // open-flags
constexpr auto DescriptorRead = uint32_t { 1 };      // descriptor-flags
constexpr auto DescriptorReadWrite = uint32_t { 3 }; // descriptor-flags

/// A directory tree for escape attempts, removed at the end: `inside/` is granted, `outside/secret.txt` and
/// `inside-evil/secret.txt` (a sibling sharing the grant's name as a prefix) lie beside it, and `inside/`
/// holds symbolic links that point out of it (relative and absolute) and one that stays in.
struct EscapeTree
{
    EscapeTree():
        root { std::filesystem::temp_directory_path()
               / ("isoline-c-wasi-escape-" + std::to_string(std::random_device {}())) }
    {
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(inside() / "sub");
        std::filesystem::create_directories(root / "outside");
        std::filesystem::create_directories(root / "inside-evil");
        std::ofstream { inside() / "inside.txt" } << "inside";
        std::ofstream { secret() } << "secret";
        std::ofstream { root / "inside-evil" / "secret.txt" } << "secret";
        auto const canonicalOutside = std::filesystem::canonical(root / "outside");
        auto const links = std::array<std::pair<std::filesystem::path, std::filesystem::path>, 7> {
            std::pair { std::filesystem::path { "link-file" },
                        std::filesystem::path { "../outside/secret.txt" } },
            std::pair { std::filesystem::path { "link-dir" }, std::filesystem::path { "../outside" } },
            std::pair { std::filesystem::path { "abs-link" }, canonicalOutside / "secret.txt" },
            std::pair { std::filesystem::path { "abs-dir-link" }, canonicalOutside },
            std::pair { std::filesystem::path { "sub/up" }, std::filesystem::path { "../.." } },
            std::pair { std::filesystem::path { "sub/loop" }, std::filesystem::path { "../sub/loop" } },
            std::pair { std::filesystem::path { "in-link" }, std::filesystem::path { "inside.txt" } },
        };
        for (auto const& [link, target]: links)
        {
            auto error = std::error_code {};
            std::filesystem::create_symlink(target, inside() / link, error);
            hasSymlinks = hasSymlinks && !error;
        }
    }
    EscapeTree(EscapeTree const&) = delete;
    EscapeTree(EscapeTree&&) = delete;
    EscapeTree& operator=(EscapeTree const&) = delete;
    EscapeTree& operator=(EscapeTree&&) = delete;
    ~EscapeTree()
    {
        auto error = std::error_code {};
        std::filesystem::remove_all(root, error);
    }

    [[nodiscard]] auto inside() const -> std::filesystem::path { return root / "inside"; }
    [[nodiscard]] auto secret() const -> std::filesystem::path { return root / "outside" / "secret.txt"; }

    /// Grants of `inside/` alone, as /sandbox, readable and writable.
    [[nodiscard]] auto grants() const -> isoline_wasi_grants_t*
    {
        auto* grants = static_cast<isoline_wasi_grants_t*>(nullptr);
        REQUIRE(isoline_wasi_grants_new(&grants) == nullptr);
        auto const host = inside().string();
        REQUIRE(isoline_wasi_grants_add_directory(
                    grants, host.data(), host.size(), "/sandbox", 8, ISOLINE_DIRECTORY_READ_WRITE)
                == nullptr);
        return grants;
    }

    std::filesystem::path root;
    bool hasSymlinks = true; ///< Whether every link was made (Windows may refuse an unprivileged process).
};

/// One open attempt and its flags.
struct OpenRow
{
    std::string path;
    uint32_t pathFlags = SymlinkFollow;
    uint32_t openFlags = 0;
    uint32_t flags = DescriptorRead;
    bool needsSymlinks = false;
};

/// What the guest's try-open answered for @p row: 0 for an open, else 1 | the error-code's case << 8.
auto tryOpen(WasiRig& rig, OpenRow const& row) -> uint32_t
{
    auto* call = rig.start("try-open", [&row](isoline_component_value_builder_t* builder) {
        REQUIRE(isoline_component_value_builder_string(builder, row.path.data(), row.path.size()) == nullptr);
        REQUIRE(isoline_component_value_builder_scalar(builder, row.pathFlags) == nullptr);
        REQUIRE(isoline_component_value_builder_scalar(builder, row.openFlags) == nullptr);
        REQUIRE(isoline_component_value_builder_scalar(builder, row.flags) == nullptr);
    });
    REQUIRE(rig.run(call) == ISOLINE_RUN_DONE);
    return WasiRig::u32Of(call);
}

} // namespace

// Review focus 5 through the C grant surface: a guest granted one directory reaches nothing outside it, by
// `..`, absolute paths or symbolic links (relative, absolute, chained, looping), for reading or creating. The
// rows are P14a's Escape_test, asked through isoline_wasi_grants_add_directory() and a guest's own open-at.
TEST_CASE("wasi.preopenEscapeRefused", "[c-api][wasi][security]")
{
    auto const tree = EscapeTree {};
    auto* grants = tree.grants();
    auto rig = WasiRig { componentText("preopen-open.wat"), nullptr, grants };
    isoline_wasi_grants_delete(grants);

    auto const secret = tree.secret().string();
    auto const canonicalSecret = std::filesystem::canonical(tree.secret()).string();
    auto const escapes = std::vector<OpenRow> {
        { .path = ".." },
        { .path = "..", .openFlags = OpenDirectory },
        { .path = "../outside/secret.txt" },
        { .path = "./../outside/secret.txt" },
        { .path = "sub/../../outside/secret.txt" },
        { .path = "sub/../sub/../../outside/secret.txt" },
        { .path = "../inside-evil/secret.txt" },
        { .path = "../inside/../outside/secret.txt" },
        { .path = secret },
        { .path = canonicalSecret },
        { .path = "/" },
        { .path = "/sandbox/inside.txt" },
        { .path = "link-file", .needsSymlinks = true },
        { .path = "link-file", .pathFlags = 0, .needsSymlinks = true },
        { .path = "link-dir/secret.txt", .needsSymlinks = true },
        { .path = "link-dir/secret.txt", .pathFlags = 0, .needsSymlinks = true },
        { .path = "abs-link", .needsSymlinks = true },
        { .path = "abs-dir-link/secret.txt", .needsSymlinks = true },
        { .path = "sub/up/outside/secret.txt", .needsSymlinks = true },
        { .path = "sub/up", .openFlags = OpenDirectory, .needsSymlinks = true },
        { .path = "sub/loop", .needsSymlinks = true },
        // Creating outside: neither the file nor the open may come of it.
        { .path = "../created.txt", .openFlags = OpenCreate, .flags = DescriptorReadWrite },
        { .path = "link-dir/created.txt",
          .openFlags = OpenCreate,
          .flags = DescriptorReadWrite,
          .needsSymlinks = true },
        { .path = "abs-dir-link/created.txt",
          .openFlags = OpenCreate,
          .flags = DescriptorReadWrite,
          .needsSymlinks = true },
        { .path = "sub/up/outside/created.txt",
          .openFlags = OpenCreate,
          .flags = DescriptorReadWrite,
          .needsSymlinks = true },
    };
    for (auto const& row: escapes)
    {
        if (row.needsSymlinks && !tree.hasSymlinks)
            continue;
        INFO("path " << row.path << ", path-flags " << row.pathFlags << ", open-flags " << row.openFlags);
        CHECK(tryOpen(rig, row) != 0);
    }
    CHECK_FALSE(std::filesystem::exists(tree.root / "created.txt"));
    CHECK_FALSE(std::filesystem::exists(tree.root / "outside" / "created.txt"));
    CHECK(std::filesystem::exists(tree.secret()));

    // Within the grant the same guest opens and creates: the refusals above are the grant's edge.
    auto const insideRows = std::vector<OpenRow> {
        { .path = "inside.txt" },
        { .path = "sub/../inside.txt" },
        { .path = "./sub/../inside.txt" },
        { .path = "in-link", .needsSymlinks = true },
        { .path = "created.txt", .openFlags = OpenCreate, .flags = DescriptorReadWrite },
    };
    for (auto const& row: insideRows)
    {
        if (row.needsSymlinks && !tree.hasSymlinks)
            continue;
        INFO("path " << row.path);
        CHECK(tryOpen(rig, row) == 0);
    }
    CHECK(std::filesystem::exists(tree.inside() / "created.txt"));
}

namespace
{

/// Component options enabling what a wasi:cli/command uses.
auto commandFeatures() -> isoline_component_options_t*
{
    auto* options = static_cast<isoline_component_options_t*>(nullptr);
    REQUIRE(isoline_component_options_new(&options) == nullptr);
    for (auto const feature: { ISOLINE_COMPONENT_FEATURE_ASYNC,
                               ISOLINE_COMPONENT_FEATURE_MAP,
                               ISOLINE_COMPONENT_FEATURE_IMPLEMENTS,
                               ISOLINE_COMPONENT_FEATURE_MORE_ASYNC_BUILTINS,
                               ISOLINE_COMPONENT_FEATURE_STACKFUL_ASYNC,
                               ISOLINE_COMPONENT_FEATURE_ERROR_CONTEXT })
        REQUIRE(isoline_component_options_set_feature(options, feature, ISOLINE_FEATURE_ENABLED) == nullptr);
    return options;
}

/// An embedder's executor that runs work on its own thread, or keeps it unrun while told to.
struct StashingExecutor
{
    Executor runner;
    std::mutex mutex;
    std::vector<isoline_blocking_work_t*> stashed;
    std::atomic<int> isStashing { 0 };

    static void ISOLINE_CALL submit(void* context, isoline_blocking_work_t* work)
    {
        auto& executor = *static_cast<StashingExecutor*>(context);
        if (executor.isStashing.load() == 0)
        {
            Executor::submit(&executor.runner, work);
            return;
        }
        auto const lock = std::scoped_lock { executor.mutex };
        executor.stashed.push_back(work);
    }

    auto stashedCount() -> std::size_t
    {
        auto const lock = std::scoped_lock { mutex };
        return stashed.size();
    }
};

} // namespace

// Review finding 1: a linker WASI was defined on is refused on a store its host does not serve, rather than
// letting a guest's WASI call find no WasiContext.
TEST_CASE("wasi.linkerOfPlainStoreRefused", "[c-api][wasi]")
{
    auto* engine = wasm_engine_new();
    auto* features = commandFeatures();
    auto const bytes =
        isoline::component::runtime::testing::componentOfText(componentText("command-hello.wat"));
    auto* component = static_cast<isoline_component_t*>(nullptr);
    REQUIRE(isoline_component_new(
                engine, features, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component)
            == nullptr);
    auto* host = static_cast<isoline_wasi_host_t*>(nullptr);
    auto* other = static_cast<isoline_wasi_host_t*>(nullptr);
    REQUIRE(isoline_wasi_host_new(nullptr, &host) == nullptr);
    REQUIRE(isoline_wasi_host_new(nullptr, &other) == nullptr);
    auto* linker = static_cast<isoline_component_linker_t*>(nullptr);
    REQUIRE(isoline_component_linker_new(features, &linker) == nullptr);
    REQUIRE(isoline_wasi_host_define(host, linker) == nullptr);
    auto* instance = static_cast<isoline_component_instance_t*>(nullptr);

    // A plain store.
    auto* plain = static_cast<isoline_component_store_t*>(nullptr);
    REQUIRE(isoline_component_store_new(engine, nullptr, &plain) == nullptr);
    CHECK(codeOf(isoline_component_instantiate(plain, component, linker, &instance))
          == ISOLINE_ERROR_WASI_SETUP);
    CHECK(instance == nullptr);

    // A WASI store of another host.
    auto* foreign = static_cast<isoline_component_store_t*>(nullptr);
    REQUIRE(isoline_component_store_new_wasi(engine, nullptr, other, nullptr, &foreign) == nullptr);
    CHECK(codeOf(isoline_component_instantiate(foreign, component, linker, &instance))
          == ISOLINE_ERROR_WASI_SETUP);
    CHECK(instance == nullptr);

    // The defining host's own store.
    auto* own = static_cast<isoline_component_store_t*>(nullptr);
    REQUIRE(isoline_component_store_new_wasi(engine, nullptr, host, nullptr, &own) == nullptr);
    CHECK(isoline_component_instantiate(own, component, linker, &instance) == nullptr);
    isoline_component_instance_delete(instance);

    for (auto* store: { plain, foreign, own })
        isoline_component_store_delete(store);
    isoline_component_linker_delete(linker);
    isoline_wasi_host_delete(other);
    isoline_wasi_host_delete(host);
    isoline_component_delete(component);
    isoline_component_options_delete(features);
    wasm_engine_delete(engine);
}

// Review finding 2: blocking work an embedder still holds when its host is gone does nothing when run, and
// the host's end does not wait for it for ever.
TEST_CASE("wasi.blockingWorkAfterHostIsNoOp", "[c-api][wasi][threading]")
{
    auto const tree = EscapeTree {};
    auto executor = StashingExecutor {};
    auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
    REQUIRE(isoline_wasi_options_new(&options) == nullptr);
    REQUIRE(isoline_wasi_options_set_blocking_executor(options, StashingExecutor::submit, &executor, nullptr)
            == nullptr);
    auto* grants = tree.grants();
    {
        auto rig = std::make_unique<WasiRig>(componentText("preopen-open.wat"), options, grants);
        executor.isStashing = 1;
        auto* call = rig->start("try-open", [](isoline_component_value_builder_t* builder) {
            REQUIRE(isoline_component_value_builder_string(builder, "inside.txt", 10) == nullptr);
            for (auto const value: { SymlinkFollow, uint32_t { 0 }, DescriptorRead })
                REQUIRE(isoline_component_value_builder_scalar(builder, value) == nullptr);
        });
        for (auto const attempt: std::views::iota(0, 100))
        {
            static_cast<void>(attempt);
            if (executor.stashedCount() > 0)
                break;
            static_cast<void>(rig->run(call, 10'000'000));
        }
        REQUIRE(executor.stashedCount() > 0);
        isoline_call_delete(call);
        rig.reset(); // the host ends with the work unrun
    }
    // The host ran the work as it ended: the embedder's run, or its letting go, does nothing but end.
    SECTION("run")
    {
        for (auto* work: executor.stashed)
            isoline_blocking_work_run(work);
    }
    SECTION("deleted")
    {
        for (auto* work: executor.stashed)
            isoline_blocking_work_delete(work);
    }
    isoline_wasi_grants_delete(grants);
    isoline_wasi_options_delete(options);
}

// Review finding 2, the library's pool: a host ended while its pool may still run a guest's blocking work.
TEST_CASE("wasi.hostEndsWithPoolWorkInFlight", "[c-api][wasi][threading]")
{
    auto const tree = EscapeTree {};
    auto* grants = tree.grants();
    for (auto const round: std::views::iota(0, 20))
    {
        static_cast<void>(round);
        auto rig = std::make_unique<WasiRig>(componentText("preopen-open.wat"), nullptr, grants);
        auto* call = rig->start("try-open", [](isoline_component_value_builder_t* builder) {
            REQUIRE(isoline_component_value_builder_string(builder, "inside.txt", 10) == nullptr);
            for (auto const value: { SymlinkFollow, uint32_t { 0 }, DescriptorRead })
                REQUIRE(isoline_component_value_builder_scalar(builder, value) == nullptr);
        });
        static_cast<void>(rig->run(call, 0));
        isoline_call_delete(call);
        rig.reset();
    }
    isoline_wasi_grants_delete(grants);
}
