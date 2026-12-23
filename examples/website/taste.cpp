// SPDX-License-Identifier: Apache-2.0
//
// The home page's glance at the API: the shortest host there is. Its value() calls throw when a step fails;
// first_call.cpp handles each failure where it happens, as the guide teaches.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <format>
#include <iostream>
#include <span>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace api = isoline::api;

namespace
{

/// Runs the guest @p wasm in a store made with @p options, and prints what its add() returns.
void run(std::span<std::byte const> wasm, api::StoreOptions const& options)
{
    // --8<-- [start:glance]
    auto const engine = api::Engine { api::EngineConfig {} };
    auto const module = engine.load(wasm).value();

    auto memory = api::HeapMemoryAllocator {};
    auto const store = api::Store::create(engine, memory, options).value();
    auto const guest = store->instantiate(module, api::Imports {}).value();

    auto const add = guest.typed<int32_t(int32_t, int32_t)>("add").value();
    std::cout << std::format("2 + 3 = {}\n", add.call(*store, 2, 3).value());
    // --8<-- [end:glance]
}

} // namespace

int main()
{
    try
    {
        auto const wasm =
            isoline::text::compileText("(module (func (export \"add\") (param i32 i32) (result i32)"
                                       " (i32.add (local.get 0) (local.get 1))))",
                                       isoline::text::TextLimits {});
        auto options = api::StoreOptions {};
        options.stackFit = api::StackFit::FitToThisThread;
        run(wasm.value(), options);
        return EXIT_SUCCESS;
    }
    catch (std::exception const& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
