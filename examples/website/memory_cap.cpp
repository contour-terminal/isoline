// SPDX-License-Identifier: Apache-2.0
//
// The website's example of a memory cap: the store's limit on all its memories' bytes makes a guest's
// memory.grow past it return -1, as the specification lets a grow fail, and the store records why.

#include <cstdint>
#include <cstdlib>
#include <format>
#include <initializer_list>
#include <iostream>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

namespace api = isoline::api;

int main()
{
    auto const engine = api::Engine { api::EngineConfig {} };
    auto memory = api::HeapMemoryAllocator {};
    // --8<-- [start:guest]
    // One page of memory (64 KiB) to begin with; grow(n) asks for n pages more and returns the old size in
    // pages, or -1 when the grow is refused.
    auto const module = website::load(engine, R"(
        (module
          (memory 1)
          (func (export "grow") (param $pages i32) (result i32)
            (memory.grow (local.get $pages))))
    )");
    // --8<-- [end:guest]

    // --8<-- [start:cap]
    auto limits = engine.config().store;
    limits.maxMemoryBytes = uint64_t { 2 } * 65'536; // Two pages for all the store's memories together.
    auto const store = website::makeStore(engine, memory, limits);
    // --8<-- [end:cap]
    auto const instance = website::start(*store, module);
    auto const grow = instance.typed<int32_t(int32_t)>("grow");
    if (!grow)
        website::fail("the guest has no function grow(i32) -> i32");

    // --8<-- [start:grow]
    // The invocation scope records the first grow it refused, and why.
    auto const invocation = store->openInvocation();
    for (auto const pages: { 1, 1 })
    {
        auto const previous = grow->call(*store, pages);
        if (!previous)
            website::fail("grow() failed");
        std::cout << std::format("grow({}) = {}\n", pages, *previous);
    }
    if (auto const refusal = invocation.refusedGrowth().memory())
        std::cout << std::format("refused: {}\n", api::describe(*refusal));
    // --8<-- [end:grow]
    return EXIT_SUCCESS;
}
