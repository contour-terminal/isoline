// SPDX-License-Identifier: Apache-2.0
//
// The website's example of the engines: the same guest on every engine this computer runs, each giving the
// same answer. The reference interpreter is the specification's oracle, never a production engine; the
// interpreter runs everywhere; the compiled engine runs where Isoline has a backend for the processor.

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <vector>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

namespace api = isoline::api;

namespace
{

// --8<-- [start:engines]
/// The configurations of every engine this computer can run.
std::vector<api::EngineConfig> availableEngines()
{
    auto configs = std::vector<api::EngineConfig> {};
    configs.push_back(api::EngineConfig { .engine = api::ExecutionEngine::Reference });
    configs.push_back(api::EngineConfig { .engine = api::ExecutionEngine::Interpreter });

    // The compiled engine needs the processor's features named, and a backend for this processor.
    auto compiled = api::EngineConfig { .engine = api::ExecutionEngine::Compiled };
    compiled.features = api::compiledFeatures();
    compiled.cpuFeatures = api::HostCpuFeatureProbe {}.features();
    if (api::checkCompiledHere(compiled))
        configs.push_back(compiled);
    return configs;
}
// --8<-- [end:engines]

} // namespace

int main()
{
    constexpr auto Guest = R"(
        (module
          (func (export "add") (param i32 i32) (result i32)
            (i32.add (local.get 0) (local.get 1))))
    )";
    // --8<-- [start:run]
    for (auto const& config: availableEngines())
    {
        auto const engine = api::Engine { config };
        auto const preparation = engine.prepareThread();
        if (!preparation)
            website::fail("cannot prepare this thread");
        auto memory = api::HeapMemoryAllocator {};
        auto const module = website::load(engine, Guest);
        auto const store = website::makeStore(engine, memory);
        auto const instance = website::start(*store, module);
        auto const add = instance.typed<int32_t(int32_t, int32_t)>("add");
        if (!add)
            website::fail("the guest has no function add(i32, i32) -> i32");
        if (add->call(*store, 2, 3) != 5)
        {
            std::cerr << api::executionEngineName(config.engine) << " disagrees\n";
            return EXIT_FAILURE;
        }
    }
    std::cout << "every available engine returned 5\n";
    // --8<-- [end:run]
    return EXIT_SUCCESS;
}
