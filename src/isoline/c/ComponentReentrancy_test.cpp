// SPDX-License-Identifier: Apache-2.0
//
// The component store's re-entrancy table (the P17b amendment's Task 8): every component row of
// ReentrancyRows, walked from inside each kind of callback the store runs (a synchronous host function, an
// asynchronous one's start, a result producer, a stream producer), gives its outcome: refused rows
// REENTRANT_CALL, allowed rows anything else, never a C++ precondition. A store deleted inside a callback
// ends with the outermost entry, and a callback the store's teardown runs finds every handle into it
// STORE_DELETED.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/c/detail/ReentrancyRows.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>

namespace detail = isoline::c::detail;

namespace
{

/// The host's WIT: a synchronous function, an asynchronous one, and a stream it gives.
constexpr auto HostWit = std::string_view { R"(package local:host;

interface api {
  hook: func();
  slow: async func();
  give: func() -> stream<u8>;
}
)" };

/// Re-exports `hook` and `slow`; `noop` does nothing; `read-one` reads one byte of the stream `give` gives,
/// waiting for it, and drops the stream.
constexpr auto Guest = std::string_view { R"((component
  (type $s (stream u8))
  (import "local:host/api" (instance $api
    (type $s (stream u8))
    (export "hook" (func))
    (export "slow" (func async))
    (export "give" (func (result $s)))))
  (alias export $api "hook" (func $hook))
  (alias export $api "slow" (func $slow))
  (alias export $api "give" (func $give))
  (core module $libc (memory (export "mem") 1))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core func $give (canon lower (func $give)))
  (core func $read (canon stream.read $s async (memory $mem)))
  (core func $drop-readable (canon stream.drop-readable $s))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core module $m
    (import "" "give" (func $give (result i32)))
    (import "" "read" (func $read (param i32 i32 i32) (result i32)))
    (import "" "drop-readable" (func $drop-readable (param i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (func (export "noop"))
    (func (export "read-one")
      (local $end i32) (local $set i32)
      (local.set $end (call $give))
      (if (i32.eq (call $read (local.get $end) (i32.const 0) (i32.const 1)) (i32.const -1))
        (then
          (local.set $set (call $set-new))
          (call $join (local.get $end) (local.get $set))
          (drop (call $wait (local.get $set) (i32.const 64)))
          (call $join (local.get $end) (i32.const 0))))
      (call $drop-readable (local.get $end))))
  (core instance $i (instantiate $m (with "" (instance
    (export "give" (func $give))
    (export "read" (func $read))
    (export "drop-readable" (func $drop-readable))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "wait" (func $wait))))))
  (export "hook" (func $hook))
  (export "slow" (func $slow))
  (func (export "noop") (canon lift (core func $i "noop")))
  (func (export "read-one") (canon lift (core func $i "read-one")))
))" };

/// The code of @p error, which it deletes; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = error == nullptr ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// Which callback the probe runs in.
enum class Kind : uint8_t
{
    SyncHost,       ///< The synchronous host function `hook`.
    AsyncStart,     ///< The asynchronous host function `slow`'s start.
    ResultProducer, ///< The producer `slow` is resolved with.
    StreamProducer, ///< The producer of the stream `give` gives.
};

/// The export that reaches each kind of callback, by Kind.
constexpr auto ExportOf = std::to_array<std::string_view>({ "hook", "slow", "slow", "read-one" });

struct Rig;

/// What the probe of one row calls from inside a callback: its error's code.
using Probe = isoline_error_code_t (*)(Rig& rig);

/// A store with an instance of Guest, its host functions running the probes in the callback of the rig's
/// kind.
struct Rig
{
    explicit Rig(Kind kind): kind { kind }, engine { wasm_engine_new() }
    {
        auto const bytes = isoline::component::runtime::testing::componentOfText(Guest);
        REQUIRE(isoline_component_new(
                    engine, nullptr, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component)
                == nullptr);
        REQUIRE(isoline_component_interface_new(HostWit.data(), HostWit.size(), "local:host/api", 14, &host)
                == nullptr);
        REQUIRE(isoline_component_interface_bind_func(host, "hook", 4, &Rig::hook, this, nullptr) == nullptr);
        REQUIRE(isoline_component_interface_bind_async_func(host, "slow", 4, &Rig::slow, this, nullptr)
                == nullptr);
        REQUIRE(isoline_component_interface_bind_func(host, "give", 4, &Rig::give, this, nullptr) == nullptr);
        REQUIRE(isoline_component_linker_new(nullptr, &linker) == nullptr);
        REQUIRE(isoline_component_linker_define_interface(linker, host) == nullptr);
        REQUIRE(isoline_component_store_new(engine, nullptr, &store) == nullptr);
        REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
        REQUIRE(isoline_component_instance_func(instance, "noop", 4, &noop) == nullptr);
    }
    Rig(Rig const&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig const&) = delete;
    Rig& operator=(Rig&&) = delete;
    ~Rig()
    {
        isoline_component_values_delete(teardownArguments);
        isoline_component_func_delete(noop);
        isoline_component_instance_delete(instance);
        isoline_component_store_delete(store);
        isoline_component_linker_delete(linker);
        isoline_component_interface_delete(host);
        isoline_component_delete(component);
        wasm_engine_delete(engine);
    }

    /// Runs the export that reaches the rig's kind of callback, which runs @p inside there.
    void enter(std::function<void(Rig&)> inside)
    {
        body = std::move(inside);
        auto const name = ExportOf[static_cast<std::size_t>(kind)];
        auto* func = static_cast<isoline_component_func_t*>(nullptr);
        REQUIRE(isoline_component_instance_func(instance, name.data(), name.size(), &func) == nullptr);
        auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
        REQUIRE(isoline_component_func_arguments(func, &builder) == nullptr);
        auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
        isoline_component_value_builder_delete(builder);
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        // How it ends is not the point: a probe of the allowed synchronous call may trap, as may-enter
        // decides.
        isoline_error_delete(isoline_component_func_call(func, arguments, &results, &trap));
        wasm_trap_delete(trap);
        isoline_component_values_delete(results);
        isoline_component_values_delete(arguments);
        isoline_component_func_delete(func);
        REQUIRE(ran);
    }

    /// Runs the body, once, in the callback of the rig's kind.
    void inside(Kind here)
    {
        if (here != kind || ran || !body)
            return;
        ran = true;
        body(*this);
    }

    static auto ISOLINE_CALL hook(void* context,
                                  isoline_component_caller_t* /*caller*/,
                                  isoline_component_values_t const* /*arguments*/,
                                  isoline_component_value_builder_t* /*results*/) -> isoline_error_t*
    {
        static_cast<Rig*>(context)->inside(Kind::SyncHost);
        return nullptr;
    }

    static void ISOLINE_CALL slow(void* context,
                                  isoline_component_caller_t* /*caller*/,
                                  isoline_component_values_t const* /*arguments*/,
                                  isoline_host_completion_t* completion)
    {
        auto& rig = *static_cast<Rig*>(context);
        if (rig.teardownArguments != nullptr)
        {
            // The cancel callback holds the completion: the call runs on until the store ends it.
            isoline_error_delete(isoline_host_completion_on_cancel(
                completion, [](void*, isoline_host_completion_t*) {}, &rig, &Rig::teardownProbe));
            isoline_host_completion_release(completion);
            return;
        }
        rig.completion = completion;
        rig.inside(Kind::AsyncStart);
        isoline_error_delete(isoline_host_completion_resolve(completion, &Rig::produce, &rig, nullptr));
        rig.completion = nullptr;
        isoline_host_completion_release(completion);
    }

    static auto ISOLINE_CALL produce(void* context, isoline_component_value_builder_t* /*results*/)
        -> isoline_error_t*
    {
        static_cast<Rig*>(context)->inside(Kind::ResultProducer);
        return nullptr;
    }

    static auto ISOLINE_CALL give(void* context,
                                  isoline_component_caller_t* /*caller*/,
                                  isoline_component_values_t const* /*arguments*/,
                                  isoline_component_value_builder_t* results) -> isoline_error_t*
    {
        return isoline_component_value_builder_stream(results, &Rig::produceStream, context, nullptr);
    }

    static auto ISOLINE_CALL produceStream(void* context,
                                           isoline_stream_destination_t* destination,
                                           isoline_stream_finish_t /*finish*/,
                                           isoline_stream_waker_t const* /*waker*/,
                                           isoline_stream_progress_t* outProgress) -> isoline_error_t*
    {
        static_cast<Rig*>(context)->inside(Kind::StreamProducer);
        auto const byte = uint8_t { 1 };
        auto written = uint32_t { 0 };
        *outProgress = ISOLINE_STREAM_DROPPED;
        return isoline_stream_destination_write(destination, &byte, 1, &written);
    }

    /// A callback of the store ended with its teardown: it calls `noop`.
    static void ISOLINE_CALL teardownProbe(void* context)
    {
        auto& rig = *static_cast<Rig*>(context);
        if (rig.teardownArguments == nullptr)
            return;
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        rig.teardownCode =
            codeOf(isoline_component_func_call(rig.noop, rig.teardownArguments, &results, nullptr));
        isoline_component_values_delete(results);
    }

    Kind kind;
    isoline_component_values_t* teardownArguments = nullptr; ///< Arms the teardown probe.
    isoline_error_code_t teardownCode = 0xFF;                ///< What the teardown probe gave.
    std::function<void(Rig&)> body;
    bool ran = false;
    isoline_host_completion_t* completion = nullptr; ///< The async start's, while it runs.
    wasm_engine_t* engine = nullptr;
    isoline_component_t* component = nullptr;
    isoline_component_interface_t* host = nullptr;
    isoline_component_linker_t* linker = nullptr;
    isoline_component_store_t* store = nullptr;
    isoline_component_instance_t* instance = nullptr;
    isoline_component_func_t* noop = nullptr;
};

/// A one-turn tick of the store.
auto probeLoop(Rig& rig) -> isoline_error_code_t
{
    auto result = isoline_tick_result_t {};
    return codeOf(isoline_component_store_tick(rig.store, &result));
}

/// Arguments of `noop`, built and finished.
auto noopArguments(Rig const& rig) -> isoline_component_values_t*
{
    auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
    isoline_error_delete(isoline_component_func_arguments(rig.noop, &builder));
    auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
    isoline_error_delete(isoline_component_value_builder_finish(builder, &arguments));
    isoline_component_value_builder_delete(builder);
    return arguments;
}

/// A call of `noop` started, its state read, cancelled, and let go of.
auto probeAsyncCall(Rig& rig) -> isoline_error_code_t
{
    auto* arguments = noopArguments(rig);
    auto* call = static_cast<isoline_call_t*>(nullptr);
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    auto const code = codeOf(isoline_component_func_call_async(rig.noop, arguments, &call, &trap));
    wasm_trap_delete(trap);
    std::ignore = isoline_call_state(call);
    isoline_error_delete(isoline_call_cancel(call));
    isoline_call_delete(call);
    isoline_component_values_delete(arguments);
    return code;
}

/// A synchronous call of `noop`: may-enter decides, a trap if not.
auto probeCall(Rig& rig) -> isoline_error_code_t
{
    auto* arguments = noopArguments(rig);
    auto* results = static_cast<isoline_component_values_t*>(nullptr);
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    auto const code = codeOf(isoline_component_func_call(rig.noop, arguments, &results, &trap));
    wasm_trap_delete(trap);
    isoline_component_values_delete(results);
    isoline_component_values_delete(arguments);
    return code;
}

/// An instantiation into the store.
auto probeInstantiate(Rig& rig) -> isoline_error_code_t
{
    auto* instance = static_cast<isoline_component_instance_t*>(nullptr);
    auto const code = codeOf(isoline_component_instantiate(rig.store, rig.component, rig.linker, &instance));
    isoline_component_instance_delete(instance);
    return code;
}

/// A copy of the async start's completion, released; nothing outside a start.
auto probeHostCompletion(Rig& rig) -> isoline_error_code_t
{
    isoline_host_completion_release(isoline_host_completion_copy(rig.completion));
    return 0;
}

/// A builder of `noop`'s arguments, finished, and the values read.
auto probeValues(Rig& rig) -> isoline_error_code_t
{
    auto* arguments = noopArguments(rig);
    auto const code = arguments == nullptr ? isoline_error_code_t { ISOLINE_ERROR_INVALID_ARGUMENT } : 0;
    std::ignore = isoline_component_values_count(arguments);
    isoline_component_values_delete(arguments);
    return code;
}

/// The store's interrupt handle, taken and let go of.
auto probeInterrupt(Rig& rig) -> isoline_error_code_t
{
    auto* handle = isoline_component_store_interrupt_handle(rig.store);
    auto const code = handle == nullptr ? isoline_error_code_t { ISOLINE_ERROR_INVALID_ARGUMENT } : 0;
    isoline_interrupt_handle_delete(handle);
    return code;
}

/// The probe of each component row a callback walks, in the order it walks them: the synchronous call last,
/// as may-enter may trap it and lock the store down. Deletion and teardown have cases of their own.
auto probes() -> std::vector<std::pair<detail::Reentry, Probe>>
{
    return {
        { detail::Reentry::ComponentLoop, &probeLoop },
        { detail::Reentry::ComponentAsyncCall, &probeAsyncCall },
        { detail::Reentry::ComponentInstantiate, &probeInstantiate },
        { detail::Reentry::HostCompletion, &probeHostCompletion },
        { detail::Reentry::ComponentValues, &probeValues },
        { detail::Reentry::Interrupt, &probeInterrupt },
        { detail::Reentry::ComponentCall, &probeCall },
    };
}

} // namespace

TEST_CASE("reentrancy.everyComponentRowBehaves", "[c-api][component]")
{
    for (auto const kind: { Kind::SyncHost, Kind::AsyncStart, Kind::ResultProducer, Kind::StreamProducer })
    {
        INFO("callback kind " << static_cast<int>(kind));
        auto rig = Rig { kind };
        auto codes = std::map<detail::Reentry, isoline_error_code_t> {};
        rig.enter([&](Rig& inside) {
            for (auto const& [entry, probe]: probes())
                codes[entry] = probe(inside);
        });
        for (auto const& [entry, probe]: probes())
        {
            auto const& row = detail::ReentrancyRows[static_cast<std::size_t>(entry)];
            INFO("row " << row.calls);
            if (row.outcome == detail::ReentryOutcome::Refused)
                CHECK(codes.at(entry) == ISOLINE_ERROR_REENTRANT_CALL);
            else
                CHECK(codes.at(entry) != ISOLINE_ERROR_REENTRANT_CALL);
        }
    }
}

TEST_CASE("reentrancy.storeDeleteInsideCallbackDeferred", "[c-api][component]")
{
    // A binding's finalizer, run as a garbage collector would from inside a callback, deletes the store: it
    // lives on to the end of the outermost entry, but takes no new one.
    for (auto const kind: { Kind::SyncHost, Kind::AsyncStart, Kind::ResultProducer, Kind::StreamProducer })
    {
        INFO("callback kind " << static_cast<int>(kind));
        auto rig = Rig { kind };
        auto inside = isoline_error_code_t { 0xFF };
        rig.enter([&](Rig& here) {
            isoline_component_store_delete(std::exchange(here.store, nullptr));
            inside = probeCall(here);
        });
        CHECK(inside == ISOLINE_ERROR_STORE_DELETED);
        CHECK(probeCall(rig) == ISOLINE_ERROR_STORE_DELETED);
    }
}

TEST_CASE("reentrancy.teardownCallbackFindsStoreDeleted", "[c-api][component]")
{
    // An asynchronous host call left running holds a cancel callback; the store's teardown ends the call and
    // lets go of the callback, whose finalizer it runs: every handle into the store is refused then.
    auto rig = Rig { Kind::AsyncStart };
    rig.teardownArguments = noopArguments(rig);
    auto* slow = static_cast<isoline_component_func_t*>(nullptr);
    REQUIRE(isoline_component_instance_func(rig.instance, "slow", 4, &slow) == nullptr);
    auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
    auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
    REQUIRE(isoline_component_func_arguments(slow, &builder) == nullptr);
    REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
    auto* call = static_cast<isoline_call_t*>(nullptr);
    REQUIRE(isoline_component_func_call_async(slow, arguments, &call, nullptr) == nullptr);
    CHECK(isoline_call_state(call) == ISOLINE_CALL_RUNNING);
    // A builder keeps its store's state alive: gone first, so that the deletion ends the store.
    isoline_component_value_builder_delete(builder);
    CHECK(rig.teardownCode == 0xFF);
    isoline_component_store_delete(std::exchange(rig.store, nullptr));
    CHECK(rig.teardownCode == ISOLINE_ERROR_STORE_DELETED);
    isoline_call_delete(call);
    isoline_component_values_delete(arguments);
    isoline_component_func_delete(slow);
}
