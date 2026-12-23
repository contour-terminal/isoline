// SPDX-License-Identifier: Apache-2.0
//
// Typed calls both ways (docs/embedding.md, "Calls and re-entrancy"): a host function made from a C++ lambda,
// and a guest function called as a C++ function, its signature checked once.

#include <cstdint>
#include <cstdlib>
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

/// Calls the guest's step(7, 0.5).
/// @param store The guest's store.
/// @param instance The guest.
/// @return The program's exit status.
int callStep(Store& store, Instance const& instance)
{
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

} // namespace

int main()
{
    auto const engine = Engine { EngineConfig {} };
    auto memory = HeapMemoryAllocator {};
    // step(n, x) asks the host to add n and x * 10.
    auto const module = website::load(engine, R"(
        (module
          (import "env" "add" (func $add (param i32 i32) (result i32)))
          (func (export "step") (param $n i64) (param $x f64) (result i32)
            (call $add (i32.wrap_i64 (local.get $n))
                       (i32.trunc_f64_s (f64.mul (local.get $x) (f64.const 10))))))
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
    return callStep(*store, instance);
}
