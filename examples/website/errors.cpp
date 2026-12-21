// SPDX-License-Identifier: Apache-2.0
//
// The website's example of a guest that goes wrong: the failure is a value, and the host carries on.

#include <cstdint>
#include <format>
#include <iostream>
#include <variant>

#include "Guest.hpp"
#include <isoline/api/TypedCall.hpp>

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
    auto const divide = instance.typed<uint32_t(uint32_t, uint32_t)>("divide");
    if (!divide)
        website::fail("the guest has no function divide(i32, i32) -> i32");

    // --8<-- [start:calls]
    for (auto const divisor: { 0U, 4U })
    {
        auto const quotient = divide->call(*store, 12U, divisor);
        if (quotient)
            std::cout << std::format("12 / {} = {}\n", divisor, *quotient);
        else if (auto const* trap = std::get_if<api::Trap>(&quotient.error().detail))
            std::cout << std::format("12 / {}: {}\n", divisor, api::specMessage(*trap));
        else
            std::cout << std::format("12 / {}: the call failed\n", divisor);
    }
    // --8<-- [end:calls]
    return EXIT_SUCCESS;
}
