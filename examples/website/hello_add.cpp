// SPDX-License-Identifier: Apache-2.0
//
// The README's taste of the embedding API, as a program that compiles and runs: the README's code block is
// the readme-includes region, a blank line, and the readme-body region from its own left margin
// (scripts/check-site-pages.py holds the README to that). It loads a guest that imports a host function and
// exports add(), and calls add(2, 3).

// --8<-- [start:readme-includes]
#include <print>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

using namespace isoline::api;
// --8<-- [end:readme-includes]

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace
{

/// Reports that the guest did not load.
/// @param error Why.
/// @return The program's exit status.
int report(LoadError const& error)
{
    std::println(stderr, "cannot load the guest: {}", describe(error));
    return EXIT_FAILURE;
}

/// Reports that the guest did not start.
/// @return The program's exit status.
int report(InstantiateError const& /*error*/)
{
    std::println(stderr, "cannot start the guest");
    return EXIT_FAILURE;
}

/// Reports that the guest has no add(i32, i32) -> i32.
/// @return The program's exit status.
int report(TypedCallError const& /*error*/)
{
    std::println(stderr, "the guest has no function add(i32, i32) -> i32");
    return EXIT_FAILURE;
}

/// Loads @p wasmBytes, starts it with a host function env.log, and prints what its add(2, 3) returns.
/// @param wasmBytes The guest.
/// @param memoryAllocator Where the guest's memory comes from.
/// @return The program's exit status.
int run(std::span<std::byte const> wasmBytes, IMemoryAllocator& memoryAllocator)
{
    // --8<-- [start:readme-body]
    auto const engine = Engine { EngineConfig { /* features, engine, limits */ } };
    auto const module = engine.load(wasmBytes);
    if (!module)
        return report(module.error()); // an invalid module, or one over a limit

    // A host function the guest may call, as a C++ function: compiled code calls it natively, its argument in
    // a register.
    auto imports = Imports {};
    imports.define(
        "env",
        "log",
        FuncType { .params = { ValueType { .kind = ValueKind::I32 } }, .results = {} },
        makeTypedHostFunction<void(int32_t)>([](int32_t value) noexcept { std::println("{}", value); }));

    auto store = Store { engine, memoryAllocator };
    auto const instance = store.instantiate(*module, imports);
    if (!instance)
        return report(instance.error());

    // A guest function, called as a C++ function: its signature is checked here, once.
    auto const add = instance->typed<int32_t(int32_t, int32_t)>("add");
    if (!add)
        return report(add.error());

    auto const sum = add->call(store, 2, 3); // std::expected: 5, or the trap
    // --8<-- [end:readme-body]
    if (!sum)
    {
        std::println(stderr, "add(2, 3) trapped");
        return EXIT_FAILURE;
    }
    std::println("add(2, 3) = {}", *sum);
    return EXIT_SUCCESS;
}

} // namespace

int main()
{
    // The guest: it imports env.log, which it does not call here, and exports add().
    constexpr auto Guest = R"(
        (module
          (import "env" "log" (func (param i32)))
          (func (export "add") (param i32 i32) (result i32)
            (i32.add (local.get 0) (local.get 1))))
    )";
    auto const wasm = isoline::text::compileText(Guest, isoline::text::TextLimits {});
    if (!wasm)
    {
        std::println(stderr, "{}", isoline::text::specMessage(wasm.error()));
        return EXIT_FAILURE;
    }
    auto memoryAllocator = HeapMemoryAllocator {};
    return run(*wasm, memoryAllocator);
}
