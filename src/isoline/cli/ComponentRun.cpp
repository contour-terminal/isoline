// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ComponentRun.hpp>

#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <core/net/EventLoop.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/cli/ComponentSupport.hpp>
#include <isoline/cli/EngineChoice.hpp>
#include <isoline/cli/GrantOptions.hpp>
#include <isoline/cli/NetworkOptions.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/wasi/CallRecorder.hpp>
#include <isoline/wasi/CommandRun.hpp>
#include <isoline/wasi/NativeWasiServices.hpp>
#include <isoline/wasi/StoreThread.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/http/ComponentNetwork.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/policy/KeyDirectoryGuard.hpp>

namespace isoline::cli
{

namespace
{
    namespace componentApi = component::api;

    /// The start of the name of the interface a wasi:http service exports, which `serve` runs (P14b D9).
    constexpr auto ServiceInterface = std::string_view { "wasi:http/handler@" };

    /// The threads the WASI services' blocking calls run on: a blocking read of standard input holds one for
    /// as long as nobody types (core::net::openStandardStreams() asks for two at least).
    constexpr auto WasiBlockingThreads = std::size_t { 2 };

    /// The longest the run waits between two looks at the pumps it spawned, after its store is gone.
    constexpr auto PumpDrainPoll = std::chrono::microseconds { 1000 };

    /// How long the run waits, after its store is gone, for the pumps it spawned on the loop to end.
    constexpr auto PumpDrainDeadline = std::chrono::seconds { 5 };

    /// The failure a command's outcome is, or nothing where the guest decided its exit status (set in
    /// @p status).
    /// @param outcome What the run ended in.
    /// @param input The component's path, for diagnostics.
    /// @param status Where the guest's exit status goes.
    /// @return Nothing; or the failure.
    [[nodiscard]] std::expected<void, Failure> outcomeFailure(wasi::CommandOutcome const& outcome,
                                                              std::string_view input,
                                                              std::optional<ExitCode>* status)
    {
        auto const message = [&] {
            return outcome.failure.value_or(componentApi::ComponentCallError {}).message();
        };
        switch (outcome.end)
        {
            case wasi::CommandEnd::Returned:
            case wasi::CommandEnd::ExitRequested: *status = ExitCode { outcome.exitCode }; return {};
            case wasi::CommandEnd::Trapped:
                return fail(Refusal::Trapped, std::format("{}: trap: {}", input, message()));
            case wasi::CommandEnd::HostFailure:
                return fail(Refusal::HostFailure, std::format("isoline: host failure: {}", message()));
            case wasi::CommandEnd::NoResult:
                return fail(
                    Refusal::HostFailure,
                    std::format("isoline: host failure: {} returned no result", wasi::CommandRunExport));
            case wasi::CommandEnd::Stuck:
                return fail(Refusal::HostFailure,
                            std::format("isoline: host failure: {} waits for nothing that can happen",
                                        wasi::CommandRunExport));
        }
        // uncovered-begin(command-end-unknown)
        return fail(Refusal::InternalError,
                    std::format("{}: error: internal error: unknown command end", input));
        // uncovered-end(command-end-unknown)
    }

    /// What runInStore() runs with; every pointer borrowed, outliving the task.
    struct StoreRun
    {
        std::string_view input;                      ///< The component's path, for diagnostics.
        api::Engine const* engine;                   ///< The component's engine.
        componentApi::ComponentConfig const* config; ///< Its features and caps.
        componentApi::Component const* component;    ///< The component.
        wasi::WasiServices const* services;          ///< The WASI services.
        wasi::WasiLimits const* limits;              ///< Their caps.
        wasi::http::WasiHttpServices const* http;    ///< The wasi:http host's network (P14b D3).
        wasi::ICallRecorder* recorder;               ///< Sees every call; none when null.
        core::net::EventLoop* loop;                  ///< Where the store is driven.
        std::optional<ExitCode>* status;             ///< Where the guest's exit status goes.
    };

    /// Instantiates the component in a store holding @p wasiContext over the WASI host's linker, and calls
    /// its `run` to its end, on the loop's thread. The store, and everything of it, ends with the task.
    [[nodiscard]] core::async::Task<std::expected<void, Failure>> runInStore(
        StoreRun run, std::unique_ptr<wasi::WasiContext> wasiContext)
    {
        auto const input = run.input;
        auto const* const wasi = wasiContext.get();
        auto const host = wasi::WasiHost { *run.services, *run.limits };
        auto const http = wasi::http::WasiHttp { host, *run.http };
        auto linker = componentApi::Linker { *run.config };
        if (auto const defined = host.define(linker).and_then([&] { return http.define(linker); }); !defined)
            // uncovered-begin(host-undefinable)
            co_return fail(Refusal::InternalError,
                           std::format("{}: error: internal error: the WASI host cannot be defined", input));
        // uncovered-end(host-undefinable)
        auto const thread = run.engine->prepareThread();
        if (!thread)
            // uncovered-begin(thread-unprepared)
            co_return fail(
                Refusal::EngineRefused,
                std::format("{}: error: the engine cannot run here: this thread cannot be prepared", input));
        // uncovered-end(thread-unprepared)
        auto const allocator = run.engine->defaultMemoryAllocator();
        auto store =
            componentApi::ComponentStore { *run.engine, *allocator, *run.config, std::move(wasiContext) };
        auto instance = store.instantiate(*run.component, linker);
        if (!instance)
            co_return std::unexpected { instantiateRefusal(instance.error(), input) };
        auto const function = instance->function(wasi::CommandRunExport);
        if (!function || !*function)
            co_return fail(Refusal::NotACommand,
                           std::format("{}: error: not a wasi:cli/command component: it exports no {}",
                                       input,
                                       wasi::CommandRunExport));
        auto callArguments = instance->argumentsFor(**function);
        if (!callArguments)
            // uncovered-begin(arguments-of-its-own-function)
            co_return fail(
                Refusal::InternalError,
                std::format("{}: error: internal error: {}", input, callArguments.error().message()));
        // uncovered-end(arguments-of-its-own-function)
        auto const built = callArguments->finish();
        if (!built)
            co_return fail(Refusal::NotACommand,
                           std::format("{}: error: not a wasi:cli/command component: {} takes arguments",
                                       input,
                                       wasi::CommandRunExport));
        wasi::recordRunExport(run.recorder);
        auto pending = store.callAsync(**function, *built);
        if (!pending)
            co_return outcomeFailure(
                wasi::failedCommandOutcome(pending.error(), wasi->exitRequest()), input, run.status);
        auto const end = co_await wasi::driveCall(run.loop, &store, &*pending);
        co_return outcomeFailure(
            wasi::commandOutcomeOf(end, *pending, wasi->exitRequest()), input, run.status);
    }
} // namespace

Work runComponent(VerbContext context,
                  VerbArguments arguments,
                  std::vector<std::byte> bytes,
                  std::optional<ExitCode>* status)
{
    auto const& input = arguments.input;
    if (arguments.isGiven(VerbOption::Invoke))
        co_return fail(
            Refusal::ComponentInput,
            std::format("{}: error: a component runs its wasi:cli/run export; --invoke names a core "
                        "module's export",
                        input));
    auto* const loop = context.environment.loop;
    if (loop == nullptr)
        co_return fail(Refusal::InternalError,
                       std::format("{}: error: internal error: no event loop", input));
    auto grants = grantsFrom(arguments, context.environment.processEnvironment, input);
    if (!grants)
        co_return fail(Refusal::CommandLine, std::format("{}: error: {}", input, grants.error()));
    auto policy = networkPolicyFrom(arguments);
    if (!policy)
        co_return fail(Refusal::CommandLine, std::format("{}: error: {}", input, policy.error()));
    auto const choice = engineConfigFrom(arguments, context.features, context.limits, context.environment);
    if (!choice)
        co_return std::unexpected { choice.error() };
    auto const engine = api::Engine { choice->config };
    auto const config = componentApi::ComponentConfig {
        .features = componentRunFeatures(),
        .limits = component::ComponentLimits { .maxComponentBytes = context.limits.maxModuleBytes }
    };
    // Uncached: P8's tool cache keeps core modules, and P11's loader seam is synchronous (left for a later
    // task).
    auto loader = componentApi::EngineCoreModuleLoader { engine };
    auto validator = componentApi::EngineCoreModuleValidator { engine };
    auto component = componentApi::Component::load(engine, bytes, config, loader, validator);
    if (!component)
        co_return std::unexpected { componentLoadFailure(component.error(), input) };
    if (arguments.isGiven(VerbOption::PrepareOnly))
        co_return std::expected<void, Failure> {};
    if (!exportsInterface(*component, wasi::CommandInterface)
        && exportsInterface(*component, ServiceInterface))
        co_return fail(
            Refusal::NotACommand,
            std::format("{}: error: not a wasi:cli/command component: it serves wasi:http/handler; use "
                        "`isoline serve`",
                        input));

    // The key directory first, created where missing, so that no grant can cover a key that does not exist
    // yet.
    auto keyDirectory = co_await openToolKeyDirectory(context.environment);
    if (!keyDirectory)
        co_return std::unexpected { keyUnavailable(keyDirectory.error(), input) };

    // The store's thread is the loop's (Task 17 ruling): the verb runs on it, and drives the store there.
    wasi::requireStoreOnLoopThread(*loop);
    auto blocking = core::async::ThreadPoolExecutor { WasiBlockingThreads };
    auto tls = co_await clientTlsFor(context, arguments, &blocking);
    if (!tls)
        co_return std::unexpected { std::move(tls.error()) };
    auto native = wasi::makeNativeWasiServices(
        *loop, blocking, context.environment.fileSystem, wasi::NativeNetworkOptions { .policy = *policy });
    auto log = wasi::CallLog {};
    auto const& logPath = arguments.option(VerbOption::WasiCallLog);
    auto* const recorder = logPath ? &log : nullptr;
    auto const services = native->services(recorder);
    auto const limits = wasi::WasiLimits {};
    auto network =
        wasi::http::ComponentNetwork { *loop, services.resolver, std::move(*policy), std::move(*tls) };
    auto const http = network.services();
    auto const guard =
        wasi::policy::KeyDirectoryGuard { context.environment.fileSystem, *keyDirectory->handle };
    auto made = co_await wasi::WasiContext::create(services, std::move(*grants), limits, &guard);
    if (!made)
        co_return std::unexpected { setupFailure(made.error(), input, *keyDirectory) };
    auto const spawnedBefore = loop->spawnedCount();
    auto outcome = co_await runInStore(StoreRun { .input = input,
                                                  .engine = &engine,
                                                  .config = &config,
                                                  .component = &*component,
                                                  .services = &services,
                                                  .limits = &limits,
                                                  .http = &http,
                                                  .recorder = recorder,
                                                  .loop = loop,
                                                  .status = status },
                                       std::move(*made));
    // The store is gone, and with it every stream end: the pumps it spawned on the loop end on their own, and
    // must before the services they read and write go.
    auto const deadline = loop->clock().now() + PumpDrainDeadline;
    while (loop->spawnedCount() > spawnedBefore && loop->clock().now() < deadline)
        co_await loop->delay(PumpDrainPoll);
    if (logPath)
        if (auto written = writeCallLog(context, *logPath, log); !written && outcome)
            outcome = std::unexpected { std::move(written.error()) };
    co_return outcome;
}

} // namespace isoline::cli
