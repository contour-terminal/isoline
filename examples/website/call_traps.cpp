// SPDX-License-Identifier: Apache-2.0
//
// The website's example of the ways a call into a guest traps: each is a value that names its trap, and the
// store stays usable for the next call.

#include <cstdint>
#include <cstdlib>
#include <format>
#include <iostream>
#include <string>
#include <variant>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

namespace api = isoline::api;

namespace
{

// --8<-- [start:describe]
/// What went wrong in a call that failed.
std::string describeFailure(api::CallError const& error)
{
    if (auto const* trap = std::get_if<api::Trap>(&error.detail))
        return std::format("it trapped: {}", api::specMessage(*trap));
    if (std::holds_alternative<api::HostFailure>(error.detail))
        return "a host function it called failed";
    return "it could not be called";
}
// --8<-- [end:describe]

} // namespace

int main()
{
    auto const engine = api::Engine { api::EngineConfig {} };
    auto memory = api::HeapMemoryAllocator {};
    auto const module = website::load(engine, R"(
        (module
          (func (export "broken") (unreachable))
          (func (export "divide") (param i32 i32) (result i32)
            (i32.div_s (local.get 0) (local.get 1))))
    )");
    auto const store = website::makeStore(engine, memory);
    auto const instance = website::start(*store, module);
    auto const broken = instance.typed<void()>("broken");
    auto const divide = instance.typed<int32_t(int32_t, int32_t)>("divide");
    if (!broken || !divide)
        website::fail("the guest lacks broken() or divide()");

    // --8<-- [start:calls]
    if (auto const called = broken->call(*store); !called)
        std::cout << "broken(): " << describeFailure(called.error()) << '\n';
    if (auto const quotient = divide->call(*store, 1, 0); !quotient)
        std::cout << "divide(1, 0): " << describeFailure(quotient.error()) << '\n';
    if (auto const quotient = divide->call(*store, INT32_MIN, -1); !quotient)
        std::cout << "divide(INT32_MIN, -1): " << describeFailure(quotient.error()) << '\n';
    if (auto const quotient = divide->call(*store, 7, 2))
        std::cout << "divide(7, 2) = " << *quotient << '\n';
    // --8<-- [end:calls]
    return EXIT_SUCCESS;
}
