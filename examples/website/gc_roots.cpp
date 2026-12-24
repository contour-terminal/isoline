// SPDX-License-Identifier: Apache-2.0
//
// The host's handles to garbage-collected objects (docs/embedding.md, "Garbage collection"): a RootScope
// releases every handle taken in it at its end, and an OwnedRoot keeps its object past every scope.

#include <array>
#include <cstdlib>
#include <optional>
#include <print>
#include <variant>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/api/Store.hpp>

using namespace isoline::api;

int main()
{
    auto const engine = Engine { EngineConfig {} };
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    // --8<-- [start:roots]
    auto const box = store.defineStructType(StructType {
        .fields = { FieldType { .storage = { .value = isoline::binary::I32 },
                                .mutability = Mutability::Var } } }); // (struct (field (mut i32)))
    if (!box)
        return EXIT_FAILURE;
    auto kept = std::optional<OwnedRoot> {};
    {
        auto const scope = RootScope { store }; // every handle taken below is released at its end
        auto const object = store.newStruct(*box, std::array { Value { I32 { 7 } } });
        if (!object)
            return EXIT_FAILURE;
        auto const field = store.structGet(*object, 0); // I32 { 7 }
        auto owned = store.own(*object);                // survives the scope
        if (!field || !owned)
            return EXIT_FAILURE;
        kept.emplace(std::move(*owned));
    }
    // --8<-- [end:roots]
    auto const field = store.structGet(kept->ref(), 0);
    if (!field)
        return EXIT_FAILURE;
    std::println("the kept box holds {}", std::get<I32>(*field).bits);
    return EXIT_SUCCESS;
}
