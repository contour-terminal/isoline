// SPDX-License-Identifier: Apache-2.0
//
// The website's example of a guest that goes wrong: the failure is a value, and the host carries on.

#include <array>
#include <cstdint>
#include <format>
#include <iostream>
#include <variant>

#include "Guest.hpp"

namespace api = isoline::api;

int main()
{
    auto const engine = api::Engine { api::EngineConfig {} };
    auto memory = api::HeapMemoryAllocator {};
    auto const module = website::load(engine, R"(
        (module
          (func (export "divide") (param i32 i32) (result i32)
            (i32.div_u (local.get 0) (local.get 1)))))");
    auto const store = website::makeStore(engine, memory);
    auto const instance = website::start(*store, module);
    auto const divide = instance.function("divide");
    if (!divide)
        website::fail("the guest has no function called divide");

    // --8<-- [start:calls]
    for (auto const divisor: { 0U, 4U })
    {
        auto const arguments = std::to_array<api::Value>({ api::I32 { 12 }, api::I32 { divisor } });
        auto results = std::array<api::Value, 1> {};
        auto const called = instance.call(*divide, arguments, results);
        if (called)
            std::cout << std::format("12 / {} = {}\n", divisor, std::get<api::I32>(results[0]).bits);
        else if (auto const* trap = std::get_if<api::Trap>(&called.error().detail))
            std::cout << std::format("12 / {}: {}\n", divisor, api::specMessage(*trap));
        else
            std::cout << std::format("12 / {}: the call failed\n", divisor);
    }
    // --8<-- [end:calls]
    return EXIT_SUCCESS;
}
