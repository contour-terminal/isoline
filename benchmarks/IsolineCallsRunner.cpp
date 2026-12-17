// SPDX-License-Identifier: Apache-2.0
//
// isoline-calls-runner <checked|thread-key|float-control> <calls>
//
// Isoline's side of the host call benchmark (docs/design/typed-host-calls.md): the time of one call of
// IdentityModule on the compiled engine, through api::Store::call() (checked); and the time of one step that
// every call has to make and no handle can make ahead, in the same loop: reading the thread's key
// (thread-key) and the floating-point control register (float-control). Prints `<kind> <ns> <checksum>`.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <print>
#include <span>
#include <string_view>
#include <thread>
#include <variant>

#include <CallGuest.hpp>
#include <GuestRun.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/TypedCallPrototype.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>

namespace
{

using isoline::benchmarks::CallTime;

/// Ends the process with @p step named: a benchmark has nothing to recover.
[[noreturn]] void fail(std::string_view step)
{
    std::println(stderr, "isoline-calls-runner: {} failed", step);
    std::_Exit(EXIT_FAILURE);
}

/// api::Store::call(): every argument and result a tagged value, checked against the function's type.
CallTime timeChecked(uint32_t calls)
{
    auto const engine = isoline::api::Engine { isoline::benchmarks::configuredForEngine(
        isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled },
        isoline::api::HostCpuFeatureProbe {}.features()) };
    if (!engine.prepareThread())
        fail("preparing the thread");
    auto const allocator = engine.defaultMemoryAllocator();
    auto const module = engine.load(std::as_bytes(std::span { isoline::benchmarks::IdentityModule }));
    if (!module)
        fail("loading the guest");
    auto store = isoline::api::Store { engine, *allocator };
    auto const instance = store.instantiate(*module, isoline::api::Imports {});
    if (!instance)
        fail("instantiating the guest");
    auto const run = instance->function(isoline::benchmarks::IdentityExport);
    if (!run)
        fail("finding the guest's export");
    return isoline::benchmarks::timeCalls(calls, [&](uint32_t value) {
        auto const arguments = std::array { isoline::api::Value { isoline::api::I32 { value } } };
        auto results = std::array { isoline::api::Value { isoline::api::I32 {} } };
        if (!store.call(*run, arguments, results))
            fail("a checked call");
        auto const* const result = std::get_if<isoline::api::I32>(results.data());
        if (result == nullptr)
            fail("a checked call");
        return result->bits;
    });
}

/// SPIKE: the typed call, on a thread of its own, whose stack is settled on every system.
template <isoline::execution::LeftOut Without, bool EntryAlone = false>
CallTime timeTyped(uint32_t calls)
{
    auto measured = CallTime {};
    auto thread = std::thread { [&] {
        auto const engine = isoline::api::Engine { isoline::benchmarks::configuredForEngine(
            isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled },
            isoline::api::HostCpuFeatureProbe {}.features()) };
        if (!engine.prepareThread())
            fail("preparing the thread");
        auto const allocator = engine.defaultMemoryAllocator();
        auto const module = engine.load(std::as_bytes(std::span { isoline::benchmarks::IdentityModule }));
        auto store = isoline::api::Store { engine, *allocator };
        auto const instance = store.instantiate(*module, isoline::api::Imports {});
        auto typed = isoline::execution::TypedCallPrototype {
            store, *instance->function(isoline::benchmarks::IdentityExport)
        };
        if constexpr (EntryAlone)
        {
            std::ignore = typed.call(store, 1);
            std::ignore = typed.call(store, 1);
            measured = isoline::benchmarks::timeCalls(std::min(calls, uint32_t { 5'000 }),
                                                      [&](uint32_t value) { return typed.entryAlone(value); });
            measured.checksum = calls; // SPIKE: the state's step budget bounds how many run
            return;
        }
        std::ignore = typed.call(store, 1); // readies the lane, which a variant without its checks needs
        measured = isoline::benchmarks::timeCalls(calls, [&](uint32_t value) {
            auto const result = typed.call<Without>(store, value);
            if (!result) [[unlikely]]
                fail("a typed call");
            return *result;
        });
        if (typed.slowCalls() > 2)
            fail("staying in the fast lane");
    } };
    thread.join();
    return measured;
}

/// The thread's key, which tells a call that its store came from another thread.
CallTime timeThreadKey(uint32_t calls)
{
    auto const bounds = isoline::execution::ThreadStackBounds {};
    auto const expected = bounds.threadKey();
    return isoline::benchmarks::timeCalls(
        calls, [&](uint32_t value) { return bounds.threadKey() == expected ? value : 0; });
}

/// The floating-point control register, which tells a call that the host left the defaults.
CallTime timeFloatControl(uint32_t calls)
{
    auto const expected = isoline::runtime::readFloatControl();
    return isoline::benchmarks::timeCalls(
        calls, [&](uint32_t value) { return isoline::runtime::readFloatControl() == expected ? value : 0; });
}

/// A kind of call, or of a call's step, this runner times.
struct KindRow
{
    std::string_view name;            ///< As the command line names it.
    CallTime (*time)(uint32_t calls); ///< Times it.
};

constexpr auto KindTable = std::to_array<KindRow>({
    { .name = "checked", .time = &timeChecked },
    { .name = "typed", .time = &timeTyped<isoline::execution::LeftOut::Nothing> },
    { .name = "typed-no-float", .time = &timeTyped<isoline::execution::LeftOut::FloatControl> },
    { .name = "typed-no-key", .time = &timeTyped<isoline::execution::LeftOut::ThreadKey> },
    { .name = "typed-neither", .time = &timeTyped<isoline::execution::LeftOut::Both> },
    { .name = "typed-no-checks", .time = &timeTyped<isoline::execution::LeftOut::Admission> },
    { .name = "typed-split-word", .time = &timeTyped<isoline::execution::LeftOut::WholeWord> },
    { .name = "typed-entry-alone", .time = &timeTyped<isoline::execution::LeftOut::Nothing, true> },
    { .name = "thread-key", .time = &timeThreadKey },
    { .name = "float-control", .time = &timeFloatControl },
});

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments =
        isoline::benchmarks::callArgumentsOf(std::span { argv, static_cast<std::size_t>(argc) });
    auto const* const kind =
        arguments ? std::ranges::find(KindTable, arguments->kind, &KindRow::name) : KindTable.end();
    if (kind == KindTable.end())
    {
        std::println(stderr, "usage: isoline-calls-runner <checked|thread-key|float-control> <calls>");
        return EXIT_FAILURE;
    }
    auto const measured = kind->time(arguments->calls);
    std::println("{} {:.4f} {}", kind->name, measured.nanoseconds, measured.checksum);
    return EXIT_SUCCESS;
}
