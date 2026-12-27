// SPDX-License-Identifier: Apache-2.0
//
// Typed calls both ways (docs/embedding.md, "Calls and re-entrancy"): a host function made from a C++ lambda,
// a guest function called as a C++ function, its signature checked once, after the guest was initialized, and a
// host function that calls back into its guest through a re-entry context ("Calling back from a host function").

#include <cstdint>
#include <cstdlib>
#include <expected>
#include <optional>
#include <print>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

using namespace isoline::api;

namespace
{

/// Reports why the guest's step() cannot be called as int32_t(int64_t, double).
/// @param error Why.
/// @return The program's exit status.
int report(TypedCallError const& error)
{
    if (error.failure == TypedCallFailure::NotExported)
        std::println(stderr, "the guest exports no step()");
    else
        std::println(stderr, "the guest's step() is not (i64, f64) -> i32");
    return EXIT_FAILURE;
}

/// Initializes the guest, which is a reactor, and calls its step(7, 0.5).
/// @param store The guest's store.
/// @param instance The guest.
/// @return The program's exit status.
int callStep(Store& store, Instance const& instance)
{
    // --8<-- [start:reactor]
    if (auto const initialize = instance.typed<void()>("_initialize"); initialize && !initialize->call(store))
    {
        std::println(stderr, "_initialize trapped");
        return EXIT_FAILURE;
    }
    // --8<-- [end:reactor]
    // --8<-- [start:typed-call]
    auto const step = instance.typed<int32_t(int64_t, double)>("step"); // or store.typed<...>(function)
    if (!step)
        return report(step.error());               // TypedCallError: no such function, or another signature
    auto const result = step->call(store, 7, 0.5); // std::expected<int32_t, CallError>
    // --8<-- [end:typed-call]
    if (!result)
    {
        std::println(stderr, "step(7, 0.5) failed");
        return EXIT_FAILURE;
    }
    std::println("step(7, 0.5) = {}", *result);
    return EXIT_SUCCESS;
}

/// Plays ping-pong with a guest: its ping(n) is n from 10 on and pong(n) below, and the host's pong(n) calls
/// ping(n + 1) back, through the re-entry context of its call.
/// @param engine The engine.
/// @param memory Allocates the store's memories.
/// @return The program's exit status.
int pingPong(Engine const& engine, HeapMemoryAllocator& memory)
{
    auto const module = website::load(engine, R"(
        (module
          (import "env" "pong" (func $pong (param i32) (result i32)))
          (func (export "ping") (param $n i32) (result i32)
            (if (result i32) (i32.ge_s (local.get $n) (i32.const 10))
              (then (local.get $n))
              (else (call $pong (local.get $n))))))
    )");
    auto const store = website::makeStore(engine, memory);
    auto imports = Imports {};
    auto const i32 = ValueType { .kind = ValueKind::I32 };
    // --8<-- [start:reentry-callable]
    auto ping = std::optional<TypedCall<int32_t(int32_t)>> {}; // made once the guest is instantiated
    imports.define(
        "env",
        "pong",
        FuncType { .params = { i32 }, .results = { i32 } },
        makeTypedHostFunction<int32_t(int32_t)>(
            [&ping](ReentryContext& context, int32_t value) noexcept -> std::expected<int32_t, Abrupt> {
                return ping->call(context, value + 1); // std::expected<int32_t, Abrupt>
            }));
    // --8<-- [end:reentry-callable]
    auto const instance = website::start(*store, module, imports);
    auto const made = instance.typed<int32_t(int32_t)>("ping");
    if (!made)
        return report(made.error());
    ping.emplace(*made);
    auto const result = ping->call(*store, 0);
    if (!result)
    {
        std::println(stderr, "ping(0) failed");
        return EXIT_FAILURE;
    }
    std::println("ping(0) = {}", *result);
    return EXIT_SUCCESS;
}

} // namespace

int main()
{
    auto const engine = Engine { EngineConfig {} };
    auto memory = HeapMemoryAllocator {};
    // step(n, x) asks the host to add n and x * 10; the 10 is there once _initialize() ran.
    auto const module = website::load(engine, R"(
        (module
          (import "env" "add" (func $add (param i32 i32) (result i32)))
          (global $scale (mut f64) (f64.const 0))
          (func (export "_initialize") (global.set $scale (f64.const 10)))
          (func (export "step") (param $n i64) (param $x f64) (result i32)
            (call $add (i32.wrap_i64 (local.get $n))
                       (i32.trunc_f64_s (f64.mul (local.get $x) (global.get $scale))))))
    )");
    auto const store = website::makeStore(engine, memory);
    auto imports = Imports {};
    auto const i32 = ValueType { .kind = ValueKind::I32 };
    // --8<-- [start:typed-host-function]
    imports.define("env",
                   "add",
                   FuncType { .params = { i32, i32 }, .results = { i32 } },
                   makeTypedHostFunction<int32_t(int32_t, int32_t)>(
                       [](int32_t a, int32_t b) noexcept { return a + b; }));
    // --8<-- [end:typed-host-function]
    auto const instance = website::start(*store, module, imports);
    if (auto const status = callStep(*store, instance); status != EXIT_SUCCESS)
        return status;
    return pingPong(engine, memory);
}
