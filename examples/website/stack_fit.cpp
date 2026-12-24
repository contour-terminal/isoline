// SPDX-License-Identifier: Apache-2.0
//
// A store whose limits are fitted to the thread that makes it (docs/embedding.md, "Limits"): Store::create()
// lowers maxNestedInvocations to what this thread's stack holds, rather than refusing the defaults.

#include <cstdlib>
#include <print>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>

using namespace isoline::api;

int main()
{
    auto const engine = Engine { EngineConfig {} };
    auto allocator = HeapMemoryAllocator {};
    // --8<-- [start:stack-fit]
    auto options = StoreOptions {};
    options.stackFit = StackFit::FitToThisThread;
    auto store = Store::create(engine, allocator, options);
    // --8<-- [end:stack-fit]
    if (!store)
    {
        std::println(stderr, "this thread's stack holds not one nesting");
        return EXIT_FAILURE;
    }
    std::println("a store fitted to this thread");
    return EXIT_SUCCESS;
}
