// SPDX-License-Identifier: Apache-2.0
//
// The website's example of threads: one engine and one module shared by two threads, each running the guest
// in a store of its own.

#include <array>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <functional>
#include <iostream>
#include <optional>
#include <thread>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

namespace api = isoline::api;

int main()
{
    auto const engine = api::Engine { api::EngineConfig {} };
    auto const module = website::load(engine, R"(
        (module
          (func $fib (export "fib") (param $n i32) (result i32)
            (if (result i32) (i32.lt_u (local.get $n) (i32.const 2))
              (then (local.get $n))
              (else (i32.add (call $fib (i32.sub (local.get $n) (i32.const 1)))
                             (call $fib (i32.sub (local.get $n) (i32.const 2))))))))
    )");

    // --8<-- [start:threads]
    // The engine and the module are immutable, and shared. Each thread prepares itself, and makes and uses a
    // store of its own: a store is used by one thread at a time.
    auto results = std::array<std::optional<int32_t>, 2> {};
    auto const run = [&](std::optional<int32_t>& result, int32_t n) {
        auto const preparation = engine.prepareThread();
        if (!preparation)
            return;
        auto memory = api::HeapMemoryAllocator {};
        auto const store = website::makeStore(engine, memory);
        auto const instance = website::start(*store, module);
        if (auto const fib = instance.typed<int32_t(int32_t)>("fib"))
            if (auto const value = fib->call(*store, n))
                result = *value;
    };
    auto first = std::thread { run, std::ref(results[0]), 20 };
    auto second = std::thread { run, std::ref(results[1]), 25 };
    first.join();
    second.join();
    // --8<-- [end:threads]

    if (!results[0] || !results[1])
        website::fail("a thread's call failed");
    std::cout << std::format("fib(20) = {}, fib(25) = {}\n", *results[0], *results[1]);
    return EXIT_SUCCESS;
}
