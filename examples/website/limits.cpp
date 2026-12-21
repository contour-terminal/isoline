// SPDX-License-Identifier: Apache-2.0
//
// The website's example of a guest that never ends: the store's step budget stops it, and the call says why.

#include <cstdlib>
#include <iostream>
#include <variant>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

namespace api = isoline::api;

int main()
{
    auto const engine = api::Engine { api::EngineConfig {} };
    auto memory = api::HeapMemoryAllocator {};
    auto const module = website::load(engine, R"(
        (module
          (func (export "spin")
            (loop $forever (br $forever))))
    )");

    // --8<-- [start:limits]
    auto limits = engine.config().store;
    limits.maxSteps = 1'000'000;        // Calls and loop rounds, then stop.
    limits.maxMemoryBytes = 16'777'216; // 16 MiB for all its memory.
    auto const store = website::makeStore(engine, memory, limits);
    // --8<-- [end:limits]
    auto const instance = website::start(*store, module);
    auto const spin = instance.typed<void()>("spin");
    if (!spin)
        website::fail("the guest has no function spin()");

    // --8<-- [start:ended]
    auto const called = spin->call(*store); // Would run forever.
    if (auto const* trap = called ? nullptr : std::get_if<api::Trap>(&called.error().detail))
        std::cout << "spin() stopped: " << api::specMessage(*trap) << '\n';
    // --8<-- [end:ended]
    return EXIT_SUCCESS;
}
