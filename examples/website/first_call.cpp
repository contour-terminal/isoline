// SPDX-License-Identifier: Apache-2.0
//
// The website's first embedding example: run a small WebAssembly program and call its one function. The
// website's pages show the regions between the --8<-- markers (website/, examples/website/CMakeLists.txt).

// --8<-- [start:program]
#include <cstdint>
#include <cstdlib>
#include <format>
#include <iostream>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace api = isoline::api;

int main()
{
    // --8<-- [start:guest]
    // The guest: a WebAssembly program with one function, "add".
    constexpr auto Guest = R"(
        (module
          (func (export "add") (param i32 i32) (result i32)
            (i32.add (local.get 0) (local.get 1))))
    )";
    auto const wasm = isoline::text::compileText(Guest, isoline::text::TextLimits {});
    if (!wasm)
    {
        std::cerr << isoline::text::specMessage(wasm.error()) << '\n';
        return EXIT_FAILURE;
    }
    // --8<-- [end:guest]

    // --8<-- [start:load]
    auto const engine = api::Engine { api::EngineConfig {} };
    auto const module = engine.load(*wasm);
    if (!module)
    {
        std::cerr << api::describe(module.error()) << '\n';
        return EXIT_FAILURE;
    }
    // --8<-- [end:load]

    // --8<-- [start:instantiate]
    auto memory = api::HeapMemoryAllocator {};
    auto options = api::StoreOptions {};
    options.stackFit = api::StackFit::FitToThisThread;
    auto const store = api::Store::create(engine, memory, options);
    if (!store)
    {
        std::cerr << "cannot make a store\n";
        return EXIT_FAILURE;
    }
    auto const instance = (*store)->instantiate(*module, api::Imports {});
    if (!instance)
    {
        std::cerr << "cannot start the guest\n";
        return EXIT_FAILURE;
    }
    // --8<-- [end:instantiate]

    // --8<-- [start:call]
    // add() as a C++ function: its signature is checked here, once.
    auto const add = instance->typed<int32_t(int32_t, int32_t)>("add");
    if (!add)
    {
        std::cerr << "the guest has no function add(i32, i32) -> i32\n";
        return EXIT_FAILURE;
    }
    auto const sum = add->call(**store, 2, 3);
    if (!sum)
    {
        std::cerr << "the call failed\n";
        return EXIT_FAILURE;
    }
    std::cout << std::format("2 + 3 = {}\n", *sum);
    return EXIT_SUCCESS;
    // --8<-- [end:call]
}
// --8<-- [end:program]
