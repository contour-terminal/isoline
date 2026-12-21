// SPDX-License-Identifier: Apache-2.0
//
// The website's example of Deterministic mode: where the specification lets an operation return any NaN,
// every engine on every host returns the canonical one.

#include <cstdint>
#include <cstdlib>
#include <format>
#include <iostream>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

namespace api = isoline::api;

int main()
{
    // --8<-- [start:config]
    auto config = api::EngineConfig {};
    config.mode = api::ExecutionMode::Deterministic;
    auto const engine = api::Engine { config };
    // --8<-- [end:config]
    auto memory = api::HeapMemoryAllocator {};
    // --8<-- [start:guest]
    // nan() adds 1 to a NaN with a payload of its own, and returns the result's bits.
    auto const module = website::load(engine, R"(
        (module
          (func (export "nan") (result i32)
            (i32.reinterpret_f32 (f32.add (f32.const nan:0x200001) (f32.const 1)))))
    )");
    // --8<-- [end:guest]
    auto const store = website::makeStore(engine, memory);
    auto const instance = website::start(*store, module);
    auto const nan = instance.typed<uint32_t()>("nan");
    if (!nan)
        website::fail("the guest has no function nan() -> i32");
    auto const bits = nan->call(*store);
    if (!bits)
        website::fail("nan() failed");
    std::cout << std::format("the NaN's bits: {:#010x}\n", *bits);
    return EXIT_SUCCESS;
}
