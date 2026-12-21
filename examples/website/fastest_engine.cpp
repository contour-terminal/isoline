// SPDX-License-Identifier: Apache-2.0
//
// The website's example of choosing the engine: native code where this computer can run it, else the
// interpreter. The guest's answer is the same either way.

#include <cstdint>
#include <format>
#include <iostream>

#include "Guest.hpp"
#include <isoline/api/TypedCall.hpp>

namespace api = isoline::api;

namespace
{

// --8<-- [start:config]
/// Native code where this computer can run it, else the interpreter.
api::EngineConfig fastestEngine()
{
    auto config = api::EngineConfig {};
    config.engine = api::bestExecutionEngine().engine;
    if (config.engine == api::ExecutionEngine::Compiled)
    {
        config.features = api::compiledFeatures();
        config.cpuFeatures = api::HostCpuFeatureProbe {}.features();
    }
    return config;
}
// --8<-- [end:config]

} // namespace

int main()
{
    // --8<-- [start:use]
    auto const engine = api::Engine { fastestEngine() };
    // Once on each thread that runs guests, kept while it runs them.
    auto const preparation = engine.prepareThread();
    if (!preparation)
        website::fail("cannot prepare this thread");
    // --8<-- [end:use]
    auto memory = api::HeapMemoryAllocator {};
    auto const module = website::load(engine, R"(
        (module
          (func (export "triangle") (param $n i32) (result i32)
            (local $sum i32)
            (loop $next
              (local.set $sum (i32.add (local.get $sum) (local.get $n)))
              (br_if $next (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))
            (local.get $sum))))");
    auto const store = website::makeStore(engine, memory);
    auto const instance = website::start(*store, module);
    auto const triangle = instance.typed<int32_t(int32_t)>("triangle");
    if (!triangle)
        website::fail("the guest has no function triangle(i32) -> i32");
    auto const sum = triangle->call(*store, 1000);
    if (!sum)
        website::fail("triangle() failed");
    std::cout << std::format("1 + 2 + ... + 1000 = {}\n", *sum);
    return EXIT_SUCCESS;
}
