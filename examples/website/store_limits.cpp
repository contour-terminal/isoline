// SPDX-License-Identifier: Apache-2.0
//
// A store's own limits (docs/embedding.md, "Limits"): the engine caps every store's memory at 1 MiB, and one
// store overrides that with 2 MiB. Its guest grows past the engine's cap, and is refused past its own.

#include <cstdint>
#include <cstdlib>
#include <print>
#include <string_view>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

using namespace isoline::api;

namespace
{

/// A guest whose grow(pages) grows its memory, of one page at first, and answers memory.grow's result.
constexpr auto Guest = R"(
    (module
      (memory 1)
      (func (export "grow") (param $pages i32) (result i32)
        (memory.grow (local.get $pages))))
)";

/// Grows the memory of a new instance of @p module in @p store by @p pages, and prints what came of it.
/// @param store The store.
/// @param module The guest.
/// @param what What the store's limits are, for the line printed.
/// @param pages How many 64 KiB pages to grow by, in two steps.
void grow(Store& store, Module const& module, std::string_view what, std::initializer_list<int32_t> pages)
{
    auto const instance = website::start(store, module);
    auto const grows = instance.typed<int32_t(int32_t)>("grow");
    if (!grows)
        website::fail("the guest has no grow(i32) -> i32");
    for (auto const step: pages)
    {
        auto const grown = grows->call(store, step);
        if (!grown)
            website::fail("grow() trapped");
        if (*grown < 0)
            std::println("{}: growing by {} pages refused", what, step);
        else
            std::println("{}: grown by {} pages from {}", what, step, *grown);
    }
}

} // namespace

int main()
{
    auto config = EngineConfig {};
    config.store.maxMemoryBytes = uint64_t { 1 } << 20; // every store of the engine: 1 MiB, 16 pages
    auto const engine = Engine { config };
    auto allocator = HeapMemoryAllocator {};
    auto const module = website::load(engine, Guest);
    {
        auto store = Store { engine, allocator };
        grow(store, module, "the engine's 1 MiB", { 23 });
    }
    // --8<-- [start:override]
    auto limits = engine.config().store; // start from the engine's, change what differs
    limits.maxMemoryBytes = uint64_t { 2 } << 20;
    auto store = Store { engine, allocator, StoreOptions { .limits = limits, .observer = nullptr } };
    // --8<-- [end:override]
    grow(store, module, "the store's 2 MiB", { 23, 9 });
    return EXIT_SUCCESS;
}
