// SPDX-License-Identifier: Apache-2.0
//
// Serving the WASI host from C++ (website/wasi/permissions.md): run a wasi:cli/command component, the peek
// guest of the CLI transcripts, with exactly three grants: one argument, one environment variable and one
// read-only directory. Its run prints what it was granted: the variable, then the file the argument names,
// read beneath the directory.

#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <core/net/PlatformLoop.hpp>

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <fstream>
#include <iterator>
#include <memory>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/api/Engine.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/wasi/Grants.hpp>
#include <isoline/wasi/NativeWasiServices.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/WasiLimits.hpp>

using namespace isoline::component::api;

namespace
{

/// The export a wasi:cli/command component runs by.
constexpr auto RunExport = std::string_view { "wasi:cli/run@0.3.2#run" };

/// The longest the store's drive waits on the event loop while the guest awaits the host.
constexpr auto HostWait = std::chrono::milliseconds { 1 };

/// How long the program waits, once the store is gone, for the stream pumps it left on the loop to end.
constexpr auto PumpDrainDeadline = std::chrono::seconds { 5 };

/// What the guest is granted, and nothing else.
isoline::wasi::Grants grants()
{
    // --8<-- [start:grants]
    auto granted = isoline::wasi::Grants {};
    granted.arguments = { "peek", "notes.txt" }; // [0] is the program's name
    granted.environment.push_back({ .name = "GREETING", .value = "hello" });
    granted.directories.push_back({ .hostDirectory = "data", // opened once, when the context is made
                                    .guestPath = "data",
                                    .access = isoline::wasi::DirectoryAccess::ReadOnly });
    // --8<-- [end:grants]
    return granted;
}

/// Turns the store until @p call resolved, giving the event loop a turn whenever the guest awaits the host.
/// @return Whether the call resolved; false when a turn failed or nothing can move the call on.
core::async::Task<bool> drive(core::net::EventLoop* loop, ComponentStore* store, PendingCall const* call)
{
    // --8<-- [start:drive]
    while (call->state() == PendingState::Running)
    {
        auto const ticked = store->tick(); // runs the host's completions, then one ready guest thread
        if (!ticked || *ticked == TickResult::Idle)
            co_return false; // a failure, or a guest waiting for nothing that can happen
        if (*ticked == TickResult::AwaitingHost)
            co_await loop->delay(HostWait); // the host's work completes on the loop
    }
    co_return true;
    // --8<-- [end:drive]
}

/// What run() needs, each borrowed for the run.
struct Command
{
    isoline::api::Engine const* engine;   ///< Runs the component's core modules.
    Component const* component;           ///< The command.
    ComponentConfig const* config;        ///< Its features.
    isoline::wasi::WasiServices services; ///< The operating system's, made by makeNativeWasiServices().
    core::net::EventLoop* loop;           ///< Where the store is driven.
};

/// Runs @p command's wasi:cli/run with grants(), on the loop's thread.
/// @return The program's exit status.
core::async::Task<int> run(Command command)
{
    // --8<-- [start:context]
    auto const limits = isoline::wasi::WasiLimits {};
    auto context = co_await isoline::wasi::WasiContext::create(command.services, grants(), limits, nullptr);
    if (!context)
    {
        std::println(
            stderr, "{}: {}", isoline::wasi::messageOf(context.error().failure), context.error().subject);
        co_return EXIT_FAILURE;
    }
    // --8<-- [end:context]

    // --8<-- [start:instantiate]
    auto const host =
        isoline::wasi::WasiHost { command.services, limits }; // one per process, shared by stores
    auto linker = Linker { *command.config };
    if (!host.define(linker))
        co_return EXIT_FAILURE;
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = ComponentStore { *command.engine, allocator, *command.config, std::move(*context) };
    auto instance = store.instantiate(*command.component, linker);
    if (!instance)
        co_return EXIT_FAILURE; // it imports what the host does not define
    // --8<-- [end:instantiate]

    // --8<-- [start:call]
    auto const function = instance->function(RunExport);
    if (!function || !*function)
        co_return EXIT_FAILURE; // not a wasi:cli/command component
    auto arguments = instance->argumentsFor(**function);
    if (!arguments)
        co_return EXIT_FAILURE;
    auto const built = arguments->finish(); // run takes none
    if (!built)
        co_return EXIT_FAILURE;
    auto pending = store.callAsync(**function, *built); // starts run, which returns at its first wait
    if (!pending || !co_await drive(command.loop, &store, &*pending))
        co_return EXIT_FAILURE;
    auto const results = pending->takeResults(); // result<_, _>: case 0 is ok
    co_return results && results->rootCount() == 1 && results->root(0).caseIndex() == 0 ? EXIT_SUCCESS
                                                                                        : EXIT_FAILURE;
    // --8<-- [end:call]
}

/// Loads peek.wat, runs it, and waits for what it left on the loop.
/// @return The program's exit status.
core::async::Task<int> runAndDrain(Command command)
{
    auto const spawnedBefore = command.loop->spawnedCount();
    auto const status = co_await run(command);
    // The store is gone, and with it every stream's end: the pumps it spawned end on their own, and must
    // before the services they read and write go.
    auto const deadline = command.loop->clock().now() + PumpDrainDeadline;
    while (command.loop->spawnedCount() > spawnedBefore && command.loop->clock().now() < deadline)
        co_await command.loop->delay(HostWait);
    co_return status;
}

/// The configuration of a command's component: WASI 0.3's features, and the async built-ins and stackful
/// lifts a toolchain's async guests use, as `isoline run` admits them.
ComponentConfig commandConfig()
{
    auto config = ComponentConfig {};
    config.features = isoline::component::ComponentFeatureSet::wasi03()
                          .with(isoline::component::ComponentFeature::StackfulAsync)
                          .with(isoline::component::ComponentFeature::MoreAsyncBuiltins);
    return config;
}

/// Reports @p message.
/// @return The program's exit status.
int fail(std::string_view message)
{
    std::println(stderr, "{}", message);
    return EXIT_FAILURE;
}

/// The program.
/// @return Its exit status.
int runProgram()
{
    auto file = std::ifstream { "peek.wat" };
    auto const text =
        std::string { std::istreambuf_iterator<char> { file }, std::istreambuf_iterator<char> {} };
    auto const bytes =
        isoline::text::compileText(text, isoline::text::TextLimits {}, isoline::component::text::Forms);
    if (!bytes)
        return fail(isoline::text::specMessage(bytes.error()));

    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto const config = commandConfig();
    auto loader = EngineCoreModuleLoader { engine };
    auto validator = EngineCoreModuleValidator { engine };
    auto const component = Component::load(engine, *bytes, config, loader, validator);
    if (!component)
        return fail("cannot load the component");

    // --8<-- [start:services]
    auto loop = core::net::PlatformLoop {};                // the host's tasks run here
    auto blocking = core::async::ThreadPoolExecutor { 2 }; // for blocking file and standard input calls
    auto native = isoline::wasi::makeNativeWasiServices(loop, blocking); // the network: denied, every row
    if (!native)
        return fail("cannot make the native WASI services");
    // --8<-- [end:services]
    return loop.blockOn(runAndDrain(Command { .engine = &engine,
                                              .component = &*component,
                                              .config = &config,
                                              .services = (*native)->services(),
                                              .loop = &loop }));
}

} // namespace

int main()
{
    return runProgram();
}
