// SPDX-License-Identifier: Apache-2.0
//
// `import isoline;` (docs/modules.md, "Using the module"): the standard headers whose names the program
// spells, then the import, which exports Isoline's names alone. <memory> comes first for GCC
// (docs/modules.md, "GCC needs <memory> before the import"). The guest is the add module's bytes, since the
// module has no text format.

// --8<-- [start:import]
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <memory>
#include <print>
#include <span>

import isoline;
// --8<-- [end:import]

namespace
{

/// (module (func (export "add") (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1))))
constexpr auto Add = std::to_array<std::uint8_t>(
    { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x07, 0x01, 0x60, 0x02, 0x7f,
      0x7f, 0x01, 0x7f, 0x03, 0x02, 0x01, 0x00, 0x07, 0x07, 0x01, 0x03, 0x61, 0x64, 0x64,
      0x00, 0x00, 0x0a, 0x09, 0x01, 0x07, 0x00, 0x20, 0x00, 0x20, 0x01, 0x6a, 0x0b });

} // namespace

int main()
{
    // --8<-- [start:engine]
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    // --8<-- [end:engine]
    auto const module = engine.load(std::as_bytes(std::span { Add }));
    if (!module)
        return EXIT_FAILURE;
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto const instance = store.instantiate(*module, isoline::api::Imports {});
    if (!instance)
        return EXIT_FAILURE;
    auto const add = instance->typed<std::int32_t(std::int32_t, std::int32_t)>("add");
    if (!add)
        return EXIT_FAILURE;
    auto const sum = add->call(store, 2, 3);
    if (!sum)
        return EXIT_FAILURE;
    std::println("add(2, 3) = {}", *sum);
    return EXIT_SUCCESS;
}
