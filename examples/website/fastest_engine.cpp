// SPDX-License-Identifier: Apache-2.0
//
// The website's example of choosing the engine: native code where this computer can run it, else the
// interpreter. The guest's answer is the same either way.

#include <array>
#include <cstdint>
#include <format>
#include <iostream>
#include <variant>

#include "Guest.hpp"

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
    if (!engine.prepareThread()) // Once on each thread that runs guests.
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
    auto const triangle = instance.function("triangle");
    auto const arguments = std::array<api::Value, 1> { api::I32 { 1000 } };
    auto results = std::array<api::Value, 1> {};
    if (!triangle || !instance.call(*triangle, arguments, results))
        website::fail("triangle() failed");
    std::cout << std::format("1 + 2 + ... + 1000 = {}\n", std::get<api::I32>(results[0]).bits);
    return EXIT_SUCCESS;
}
