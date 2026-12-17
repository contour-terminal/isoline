// SPDX-License-Identifier: Apache-2.0
//
// The website's example of a guest that never ends: a step budget stops it, and so does another thread.

#include <chrono>
#include <iostream>
#include <thread>

#include "Guest.hpp"

namespace api = isoline::api;

namespace
{

constexpr auto Guest = R"(
    (module
      (func (export "spin")
        (loop $forever (br $forever))))
)";

/// Calls the guest's endless spin() and says how it ended.
void spin(api::Instance const& instance)
{
    auto const function = instance.function("spin");
    if (!function)
        website::fail("the guest has no function called spin");
    // --8<-- [start:ended]
    auto const called = instance.call(*function, {}, {});
    if (!called && called.error().failure() == api::CallFailure::Interrupted)
        std::cout << "stopped by another thread\n";
    else if (!called)
        std::cout << "stopped by its limits\n";
    // --8<-- [end:ended]
}

} // namespace

int main()
{
    auto const engine = api::Engine { api::EngineConfig {} };
    auto memory = api::HeapMemoryAllocator {};
    auto const module = website::load(engine, Guest);

    {
        // --8<-- [start:limits]
        auto limits = api::StoreLimits {};
        limits.maxSteps = 1'000'000;        // Calls and loop rounds, then stop.
        limits.maxMemoryBytes = 16'777'216; // 16 MiB for all its memory.
        auto const store = website::makeStore(engine, memory, limits);
        // --8<-- [end:limits]
        spin(website::start(*store, module));
    }
    {
        auto const store = website::makeStore(engine, memory);
        auto const instance = website::start(*store, module);
        // --8<-- [start:interrupt]
        auto watchdog = std::thread { [interrupter = store->interrupter()] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 50 });
            interrupter->interrupt();
        } };
        spin(instance); // Would run forever.
        watchdog.join();
        // --8<-- [end:interrupt]
    }
    return EXIT_SUCCESS;
}
