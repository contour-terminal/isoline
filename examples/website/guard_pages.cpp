// SPDX-License-Identifier: Apache-2.0
//
// Guard pages in place of explicit bounds checks (docs/embedding.md, "Bounds checks: explicit or guard
// pages"): the process's fault handler, a compiled engine whose memories are laid out with guards, and a
// guest's access past its memory, which faults and comes back as the same trap an explicit check would give.

#include <cstdint>
#include <cstdlib>
#include <print>
#include <string_view>
#include <variant>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

namespace
{

/// Reports @p message.
/// @param message What went wrong.
/// @return The program's exit status.
int fail(std::string_view message)
{
    std::println(stderr, "{}", message);
    return EXIT_FAILURE;
}

/// Loads a guest into a guard-page engine and reads past its one page of memory.
/// @return The program's exit status.
int run()
{
    // --8<-- [start:guard-pages]
    using namespace isoline::api; // every name below is isoline::api's, so `import isoline;` reaches them too
    auto const handler = FaultHandler::install(FaultHandlerConfig {}, systemFaultInterception());
    if (!handler)
        return fail("cannot install the fault handler");
    auto config = EngineConfig {};
    config.engine = ExecutionEngine::Compiled;
    config.features = compiledFeatures();
    config.cpuFeatures = HostCpuFeatureProbe {}.features(); // the features the code may use
    config.guardPages = GuardPageMode {
        .layout = layoutOf(
            LayoutRow::WasmtimeParity, StoreLimits {}.maxMemoryBytes, SystemVirtualMemory {}.pageSize()),
        .faultHandler = *handler,
    };
    auto const engine = Engine { config };
    // --8<-- [end:guard-pages]

    // Every thread that runs guest code in guard mode prepares itself first.
    auto const preparation = engine.prepareThread();
    if (!preparation)
        return fail("cannot prepare this thread");
    // Its memories reserved with the engine's layout, guards included.
    auto const memory = engine.defaultMemoryAllocator();
    auto const module = website::load(engine, R"(
        (module
          (memory 1)
          (func (export "peek") (param $at i32) (result i32)
            (i32.load (local.get $at))))
    )");
    auto const store = website::makeStore(engine, *memory);
    auto const instance = website::start(*store, module);
    auto const peek = instance.typed<int32_t(int32_t)>("peek");
    if (!peek)
        return fail("the guest has no peek(i32) -> i32");
    auto const inside = peek->call(*store, 0);
    if (!inside)
        return fail("peek(0) failed");
    std::println("peek(0) = {}", *inside);
    auto const outside = peek->call(*store, 65536);
    auto const* const trap = outside ? nullptr : std::get_if<Trap>(&outside.error().detail);
    if (trap == nullptr)
        return fail("peek(65536) did not trap");
    std::println("peek(65536) trapped: {}", specMessage(*trap));
    return EXIT_SUCCESS;
}

} // namespace

int main()
{
    return run();
}
