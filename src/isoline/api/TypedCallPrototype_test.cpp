// SPDX-License-Identifier: Apache-2.0
// SPIKE (#385): each case fails when the check it names is taken out of TypedCallPrototype.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>

#include <pthread.h>

#include <isoline/api/Engine.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/TypedCallPrototype.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/text/TopLevel.hpp>

using namespace isoline;
using execution::TypedCallPrototype;

namespace
{
constexpr auto Wat = std::string_view { R"((module
  (func $id (export "id") (param i32) (result i32) (local.get 0))
  (func $sum (export "sum") (param i32) (result i32)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 0))
      (else (i32.add (local.get 0) (call $sum (i32.sub (local.get 0) (i32.const 1)))))))
  (func (export "trap") (param i32) (result i32)
    (if (i32.eq (local.get 0) (i32.const 7)) (then (unreachable))) (local.get 0))
  (func $deep (export "deep") (param i32) (result i32) (local i64 i64 i64 i64 i64 i64 i64 i64)
    (i32.add (i32.const 1) (call $deep (i32.add (local.get 0) (i32.const 1)))))
  (func (export "third") (param i32) (result i32)
    (i32.reinterpret_f32 (f32.div (f32.const 1) (f32.convert_i32_u (local.get 0))))))
)" };

struct Guest
{
    explicit Guest(runtime::StoreLimits limits = {}, runtime::ExecutionMode mode = runtime::ExecutionMode::Production):
        engine { [&] {
            auto config = api::EngineConfig { .engine = api::ExecutionEngine::Compiled };
            config.mode = mode;
            config.store = limits;
            if (mode == runtime::ExecutionMode::Deterministic)
                config.nativeStackBytes = execution::requiredNativeStack(*execution::hostFrameRule(), limits, compiler::machine::WideValues::No);
            config.features = compiler::compiledFeatures();
            config.cpuFeatures = api::HostCpuFeatureProbe {}.features();
            return config;
        }() },
        allocator { engine.defaultMemoryAllocator() },
        store { engine, *allocator },
        instance { [&] {
            auto const module = engine.load(*text::compileText(Wat, text::TextLimits {}));
            if (!module)
                throw std::runtime_error { "load " + std::to_string(module.error().index()) };
            auto made = store.instantiate(*module, api::Imports {});
            if (!made)
                throw std::runtime_error { "instantiate " + std::to_string(made.error().index()) };
            return *made;
        }() }
    {
    }
    TypedCallPrototype typed(std::string_view name) { return { store, *instance.function(name) }; }
    std::expected<uint32_t, api::CallError> checked(std::string_view name, uint32_t argument)
    {
        auto const arguments = std::array { api::Value { api::I32 { argument } } };
        auto results = std::array { api::Value { api::I32 {} } };
        auto const called = store.call(*instance.function(name), arguments, results);
        if (!called)
            return std::unexpected { called.error() };
        return std::get<api::I32>(results[0]).bits;
    }
    api::Engine engine;
    std::unique_ptr<runtime::IMemoryAllocator> allocator;
    api::Store store;
    api::Instance instance;
};

std::optional<runtime::TrapCode> trapOf(std::expected<uint32_t, api::CallError> const& result)
{
    if (result)
        return std::nullopt;
    return std::get<runtime::Trap>(result.error().detail).code;
}

/// Runs @p work on a thread of its own with a stack of 16 MiB, which is settled on every system.
void onThread(std::function<void()> const& work)
{
    struct Run
    {
        std::function<void()> const* work;
        std::exception_ptr failed {};
    };
    auto run = Run { &work };
    auto attributes = pthread_attr_t {};
    REQUIRE(::pthread_attr_init(&attributes) == 0);
    REQUIRE(::pthread_attr_setstacksize(&attributes, std::size_t { 16 } << 20U) == 0);
    auto thread = pthread_t {};
    auto const body = [](void* argument) -> void* {
        auto& told = *static_cast<Run*>(argument);
        try
        {
            (*told.work)();
        }
        catch (...)
        {
            told.failed = std::current_exception();
        }
        return nullptr;
    };
    REQUIRE(::pthread_create(&thread, &attributes, body, &run) == 0);
    REQUIRE(::pthread_join(thread, nullptr) == 0);
    ::pthread_attr_destroy(&attributes);
    if (run.failed)
        std::rethrow_exception(run.failed);
}
} // namespace

TEST_CASE("TypedCallPrototype.agreesWithTheCheckedCallAtEveryStepLimit")
{
    onThread([] {
        for (auto const mode: { runtime::ExecutionMode::Production, runtime::ExecutionMode::Deterministic })
            for (auto steps = uint64_t { 1 }; steps < 24; ++steps)
                for (auto depth = uint32_t { 1 }; depth < 14; depth += 3)
                {
                    auto limits = runtime::StoreLimits {};
                    limits.maxSteps = steps;
                    limits.maxCallDepth = depth;
                    limits.maxStackValues = 4 * depth + 2;
                    auto guest = Guest { limits, mode };
                    auto typed = guest.typed("sum");
                    std::ignore = typed.call(guest.store, 0); // readies the lane
                    auto const before = typed.slowCalls();
                    for (auto argument = uint32_t { 0 }; argument < 10; ++argument)
                    {
                        auto const expected = guest.checked("sum", argument);
                        auto const used = guest.store.used(runtime::Limit::Steps);
                        std::ignore = guest.checked("id", 0); // leaves other counts behind than the call below
                        auto const actual = typed.call(guest.store, argument);
                        REQUIRE(actual.has_value() == expected.has_value());
                        REQUIRE(trapOf(actual) == trapOf(expected));
                        if (expected)
                            REQUIRE(*actual == *expected);
                        REQUIRE(guest.store.used(runtime::Limit::Steps) == used);
                        REQUIRE(guest.store.used(runtime::Limit::StackValues) == 0);
                    }
                    REQUIRE(typed.slowCalls() == before);
                }
    });
}

TEST_CASE("TypedCallPrototype.aTrapLeavesTheStoreUsable")
{
    onThread([] {
        auto guest = Guest {};
        auto typed = guest.typed("trap");
        std::ignore = typed.call(guest.store, 0);
        for (auto argument = uint32_t { 0 }; argument < 20; ++argument)
        {
            auto const result = typed.call(guest.store, argument);
            if (argument == 7)
                CHECK(trapOf(result) == runtime::TrapCode::Unreachable);
            else
                CHECK(result == argument);
        }
        CHECK(typed.slowCalls() == 1);
        auto deep = guest.typed("deep");
        std::ignore = typed.call(guest.store, 0);
        CHECK(trapOf(deep.call(guest.store, 0)) == runtime::TrapCode::CallStackExhausted);
        CHECK(trapOf(deep.call(guest.store, 0)) == runtime::TrapCode::CallStackExhausted);
        CHECK(deep.slowCalls() == 1); // each handle readies its own lane
        CHECK(typed.call(guest.store, 3) == 3U);
    });
}

TEST_CASE("TypedCallPrototype.anInterruptBetweenCallsTraps")
{
    onThread([] {
        auto guest = Guest {};
        auto typed = guest.typed("id");
        std::ignore = typed.call(guest.store, 0);
        CHECK(typed.call(guest.store, 5) == 5U);
        guest.store.interrupter()->interrupt();
        CHECK(trapOf(typed.call(guest.store, 5)) == runtime::TrapCode::Interrupted);
        CHECK(typed.slowCalls() == 1);
    });
}

TEST_CASE("TypedCallPrototype.theHostsRoundingModeDoesNotReachTheGuest")
{
    onThread([] {
        auto guest = Guest {};
        auto typed = guest.typed("third");
        auto const expected = typed.call(guest.store, 3);
        std::fesetround(FE_UPWARD);
        auto const upward = typed.call(guest.store, 3);
        std::fesetround(FE_DOWNWARD);
        auto const downward = typed.call(guest.store, 3);
        CHECK(std::fegetround() == FE_DOWNWARD);
        std::fesetround(FE_TONEAREST);
        CHECK(upward == *expected);
        CHECK(downward == *expected);
        CHECK(typed.slowCalls() == 3);
    });
}

namespace
{
struct Reused
{
    Guest* guest;
    TypedCallPrototype* deep;
    std::optional<runtime::TrapCode> trap;
};

void runOnStack(std::byte* stack, std::size_t bytes, Reused& reused)
{
    auto attributes = pthread_attr_t {};
    REQUIRE(::pthread_attr_init(&attributes) == 0);
    REQUIRE(::pthread_attr_setstack(&attributes, stack, bytes) == 0);
    auto thread = pthread_t {};
    auto const run = [](void* argument) -> void* {
        auto& told = *static_cast<Reused*>(argument);
        told.trap = trapOf(told.deep->call(told.guest->store, 0));
        told.trap = trapOf(told.deep->call(told.guest->store, 0));
        return nullptr;
    };
    REQUIRE(::pthread_create(&thread, &attributes, run, &reused) == 0);
    REQUIRE(::pthread_join(thread, nullptr) == 0);
    ::pthread_attr_destroy(&attributes);
}
} // namespace

TEST_CASE("TypedCallPrototype.aReusedStackIsNotTheFinishedThreads")
{
    // #390's crash: the second thread's stack, a fraction of the first's, ends where the first's did.
    constexpr auto Large = std::size_t { 8 } << 20U;
    constexpr auto Small = std::size_t { 512 } << 10U;
    auto* const memory = static_cast<std::byte*>(std::aligned_alloc(std::size_t { 64 } * 1024, Large));
    auto guest = Guest {};
    auto deep = guest.typed("deep");
    for (auto const bytes: { Large, Small, Large, Small })
    {
        auto reused = Reused { .guest = &guest, .deep = &deep, .trap = std::nullopt };
        auto const before = deep.slowCalls();
        runOnStack(memory + (Large - bytes), bytes, reused);
        CHECK(reused.trap == runtime::TrapCode::CallStackExhausted);
        CHECK(deep.slowCalls() == before + 1); // each thread's first call is checked, its second is not
    }
    std::free(memory);
}

TEST_CASE("TypedCallPrototype.aNewModulesCodeIsSynchronized")
{
    // Code another thread adds to the store: this thread has not synchronized since, so its next call is checked.
    onThread([] {
        auto guest = Guest {};
        auto typed = guest.typed("id");
        std::ignore = typed.call(guest.store, 0);
        CHECK(typed.call(guest.store, 1) == 1U);
        CHECK(typed.slowCalls() == 1);
        onThread([&] { std::ignore = *guest.store.instantiate(*guest.engine.load(*text::compileText(Wat, text::TextLimits {})), api::Imports {}); });
        CHECK(typed.call(guest.store, 2) == 2U);
        CHECK(typed.slowCalls() == 2);
        CHECK(typed.call(guest.store, 3) == 3U);
        CHECK(typed.slowCalls() == 2);
    });
}

TEST_CASE("TypedCallPrototype.anotherStoreIsRefused")
{
    onThread([] {
        auto guest = Guest {};
        auto other = Guest {};
        auto typed = guest.typed("id");
        std::ignore = typed.call(guest.store, 0);
        auto const result = typed.call(other.store, 1);
        REQUIRE_FALSE(result.has_value());
        CHECK(std::holds_alternative<api::ForeignHandle>(result.error().detail));
    });
}

TEST_CASE("TypedCallPrototype.theFloorFollowsTheCaller")
{
    // The grant is counted from each call's own frame: a caller 256 KiB deeper gets the same room, not what a
    // shallower call left of it.
    onThread([] {
        auto limits = runtime::StoreLimits {};
        limits.maxCallDepth = 1'000'000; // so that the native stack is what ends the recursion
        limits.maxStackValues = 1'000'000'000;
        auto guest = Guest { limits };
        auto deep = guest.typed("deep");
        std::ignore = deep.call(guest.store, 0);
        auto const stepsOf = [&] {
            REQUIRE(trapOf(deep.call(guest.store, 0)) == runtime::TrapCode::CallStackExhausted);
            return guest.store.used(runtime::Limit::Steps);
        };
        auto const shallow = stepsOf();
        auto const deeper = [&]() __attribute__((noinline)) {
            auto volatile* const room = static_cast<std::byte*>(__builtin_alloca(std::size_t { 256 } << 10U));
            *room = std::byte { 1 };
            return stepsOf();
        }();
        CHECK(deep.slowCalls() == 1);
        CHECK(shallow > 1'000);
        CHECK(shallow < 900'000);
        CHECK(deeper <= shallow + 1);
        CHECK(shallow <= deeper + 1);
    });
}

TEST_CASE("TypedCallPrototype.aWiderHostFunctionTakesTheCheckedPathOnce")
{
    // A host function added since the last entry may need wider scratch, which only the checked path makes.
    onThread([] {
        auto guest = Guest {};
        auto typed = guest.typed("id");
        std::ignore = typed.call(guest.store, 0);
        CHECK(typed.call(guest.store, 1) == 1U);
        CHECK(typed.slowCalls() == 1);
        auto const type = api::FuncType { .params = std::vector<binary::ValueType>(40, binary::I32), .results = {} };
        auto const none = [](runtime::HostContext&, std::span<api::Value const>, std::span<api::Value>) noexcept
            -> std::expected<void, runtime::Abrupt> { return {}; };
        REQUIRE(guest.store.define(type, runtime::makeHostFunction(none)).has_value());
        CHECK(typed.call(guest.store, 2) == 2U);
        CHECK(typed.slowCalls() == 2);
        CHECK(typed.call(guest.store, 3) == 3U);
        CHECK(typed.slowCalls() == 2);
    });
}

TEST_CASE("TypedCallPrototype.aNestedCallTakesTheCheckedPathAndSharesTheBudget")
{
    // A host function calling back through the handle: the inner call is nested, so it is checked, and its steps
    // are the outer call's.
    onThread([] {
        auto guest = Guest {};
        auto inner = guest.typed("sum");
        std::ignore = inner.call(guest.store, 0);
        auto const type = api::FuncType { .params = { binary::I32 }, .results = { binary::I32 } };
        auto const callBack = [&](runtime::HostContext&, std::span<api::Value const> args, std::span<api::Value> results) noexcept
            -> std::expected<void, runtime::Abrupt> {
            results[0] = api::I32 { inner.call(guest.store, std::get<api::I32>(args[0]).bits).value() };
            return {};
        };
        auto const outerModule = guest.engine.load(*text::compileText(
            R"((module (import "h" "f" (func $f (param i32) (result i32)))
                 (func (export "run") (param i32) (result i32) (i32.add (call $f (local.get 0)) (call $f (local.get 0))))))",
            text::TextLimits {}));
        auto const outer = guest.store.instantiate(
            *outerModule, api::Imports {}.define("h", "f", type, runtime::makeHostFunction(callBack)));
        auto typed = TypedCallPrototype { guest.store, *outer->function("run") };
        std::ignore = inner.call(guest.store, 0); // ready again, after the host function and the module
        CHECK(inner.call(guest.store, 1) == 1U);
        CHECK(typed.call(guest.store, 10) == 110U);
        auto const checkedSteps = guest.store.used(runtime::Limit::Steps);
        auto const before = inner.slowCalls();
        CHECK(typed.call(guest.store, 10) == 110U);
        CHECK(typed.slowCalls() == 1);
        CHECK(inner.slowCalls() == before + 2);
        CHECK(guest.store.used(runtime::Limit::Steps) == checkedSteps);
        CHECK(checkedSteps > 20);
    });
}

TEST_CASE("TypedCallPrototype.aCallAtTheStacksEndIsCheckedAndTrapsAsTheCheckedOne")
{
    // Where the entry itself would not fit above the native floor, the lane is shut, and the checked path refuses.
    onThread([] {
        auto guest = Guest {};
        auto typed = guest.typed("id");
        std::ignore = typed.call(guest.store, 0);
        CHECK(typed.call(guest.store, 1) == 1U);
        CHECK(typed.slowCalls() == 1);
        auto const lowest = *execution::ThreadStackBounds {}.lowestUsableAddress();
        auto const here = execution::currentStackAddress();
        auto const left = std::size_t { (2 * execution::StubReserve) + 256 }; // below floor + EntryOverheadBytes
        auto result = std::expected<uint32_t, api::CallError> { 0U };
        auto reference = result;
        [&]() __attribute__((noinline)) {
            auto volatile* const room = static_cast<std::byte*>(__builtin_alloca(here - lowest - left));
            *room = std::byte { 1 };
            result = typed.call(guest.store, 2);
            reference = guest.checked("id", 2);
        }();
        CHECK(trapOf(reference) == runtime::TrapCode::CallStackExhausted);
        CHECK(trapOf(result) == runtime::TrapCode::CallStackExhausted);
        CHECK(typed.slowCalls() == 2);
        CHECK(typed.call(guest.store, 3) == 3U);
    });
}
