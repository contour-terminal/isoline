// SPDX-License-Identifier: Apache-2.0
//
// The website's first embedding example: run a small WebAssembly program and call its one function. The
// website's pages show the regions between the --8<-- markers (website/, examples/website/CMakeLists.txt).

// --8<-- [start:program]
#include <array>
#include <cstdlib>
#include <format>
#include <iostream>
#include <variant>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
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
    auto const add = instance->function("add");
    if (!add)
    {
        std::cerr << "the guest has no function called add\n";
        return EXIT_FAILURE;
    }
    auto const arguments = std::to_array<api::Value>({ api::I32 { 2 }, api::I32 { 3 } });
    auto results = std::array<api::Value, 1> {};
    if (!instance->call(*add, arguments, results))
    {
        std::cerr << "the call failed\n";
        return EXIT_FAILURE;
    }
    std::cout << std::format("2 + 3 = {}\n", std::get<api::I32>(results[0]).bits);
    return EXIT_SUCCESS;
    // --8<-- [end:call]
}
// --8<-- [end:program]
