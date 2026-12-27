// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ComponentRun.hpp>

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/StandardStreams.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/cli/ComponentSupport.hpp>
#include <isoline/cli/EngineChoice.hpp>
#include <isoline/cli/GrantOptions.hpp>
#include <isoline/cli/GuestDrive.hpp>
#include <isoline/cli/NetworkOptions.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/wasi/BlockingExecutor.hpp>
#include <isoline/wasi/CallRecorder.hpp>
#include <isoline/wasi/CommandRun.hpp>
#include <isoline/wasi/LoopTurn.hpp>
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

    /// The longest the run waits between two looks at the pumps it spawned, after its store is gone.
    constexpr auto PumpDrainPoll = std::chrono::microseconds { 1000 };

    /// How long the run waits, after its store is gone, for the pumps it spawned on the loop to end.
    constexpr auto PumpDrainDeadline = std::chrono::seconds { 5 };

    /// The end of a guest a command's outcome is, or the failure.
    /// @param outcome What the run ended in.
    /// @param input The component's path, for diagnostics.
    /// @return The end; or the failure.
    [[nodiscard]] GuestOutcome guestOutcome(wasi::CommandOutcome const& outcome, std::string_view input)
    {
        auto const message = [&] {
            return outcome.failure.value_or(componentApi::ComponentCallError {}).message();
        };
        switch (outcome.end)
        {
            case wasi::CommandEnd::Returned:
            case wasi::CommandEnd::ExitRequested:
                return GuestEnd { .kind = GuestEndKind::Finished, .status = ExitCode { outcome.exitCode } };
            case wasi::CommandEnd::Stopped: return GuestEnd { .kind = GuestEndKind::Stopped };
            case wasi::CommandEnd::Trapped:
                // Nothing but the hook's owner interrupts the store.
                if (outcome.failure.has_value()
                    && outcome.failure->failure == componentApi::ComponentCallFailure::Interrupted)
                    return GuestEnd { .kind = GuestEndKind::Stopped };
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

    /// Whether an instantiation, which runs start functions, failed because the store was interrupted.
    [[nodiscard]] bool isInterrupted(componentApi::InstantiateComponentError const& error)
    {
        auto const* const failure = std::get_if<component::runtime::InstantiationFailure>(&error);
        auto const* const trap =
            failure != nullptr ? std::get_if<component::canonical::Trap>(&failure->detail) : nullptr;
        return trap != nullptr && trap->code == component::canonical::TrapCode::Interrupted;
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
        ITurnHook* turns;                            ///< Asked between the guest's turns; none when null.
    };

    /// Instantiates the component in a store holding @p wasiContext over the WASI host's linker, and calls
    /// its `run` to its end, on the loop's thread. The store, and everything of it, ends with the task.
    [[nodiscard]] core::async::Task<GuestOutcome> runInStore(StoreRun run,
                                                             std::unique_ptr<wasi::WasiContext> wasiContext)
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
        auto const notice =
            StoreNotice { run.turns, GuestStore { .interrupter = store.interrupter(), .component = &store } };
        // A core module's start function is guest code.
        if (askBetweenTurns(run.turns) == Turn::End)
            co_return GuestEnd { .kind = GuestEndKind::Stopped };
        auto instance = store.instantiate(*run.component, linker);
        if (!instance && isInterrupted(instance.error()))
            co_return GuestEnd { .kind = GuestEndKind::Stopped };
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
        if (askBetweenTurns(run.turns) == Turn::End)
            co_return GuestEnd { .kind = GuestEndKind::Stopped };
        wasi::recordRunExport(run.recorder);
        auto pending = store.callAsync(**function, *built);
        if (!pending)
            co_return guestOutcome(wasi::failedCommandOutcome(pending.error(), wasi->exitRequest()), input);
        auto const end = co_await wasi::driveCall(run.loop, &store, &*pending, run.turns);
        co_return guestOutcome(wasi::commandOutcomeOf(end, *pending, wasi->exitRequest()), input);
    }

    /// The native services over the tool's loop and file system.
    /// @param loaded The component, whose policy the network keeps to.
    /// @param blocking Where blocking calls run.
    /// @param streams The guest's standard streams, of which none is a terminal; none: the process's.
    [[nodiscard]] std::unique_ptr<wasi::NativeWasiServices> nativeServices(
        LoadedComponent const& loaded,
        core::async::IExecutor& blocking,
        std::optional<core::net::StandardStreams> streams)
    {
        auto& environment = loaded.context.environment;
        auto network = wasi::NativeNetworkOptions { .policy = loaded.policy };
        if (!streams)
            return wasi::makeNativeWasiServices(
                *environment.loop, blocking, environment.fileSystem, std::move(network));
        return std::make_unique<wasi::NativeWasiServices>(*environment.loop,
                                                          blocking,
                                                          environment.fileSystem,
                                                          std::move(*streams),
                                                          wasi::TerminalPresence {},
                                                          std::move(network));
    }
} // namespace

std::expected<LoadedComponent, Failure> loadComponent(VerbContext const& context,
                                                      VerbArguments arguments,
                                                      std::span<std::byte const> bytes,
                                                      DebugSetup const* debugged,
                                                      std::optional<wasi::Grants> given)
{
    auto const& input = arguments.input;
    if (arguments.isGiven(VerbOption::Invoke))
        return fail(Refusal::ComponentInput,
                    std::format("{}: error: a component runs its wasi:cli/run export; --invoke names a core "
                                "module's export",
                                input));
    if (context.environment.loop == nullptr)
        return fail(Refusal::InternalError, std::format("{}: error: internal error: no event loop", input));
    auto grants = given.has_value() ? std::expected<wasi::Grants, std::string> { *std::move(given) }
                                    : grantsFrom(arguments, context.environment.processEnvironment, input);
    if (!grants)
        return fail(Refusal::CommandLine, std::format("{}: error: {}", input, grants.error()));
    auto policy = networkPolicyFrom(arguments);
    if (!policy)
        return fail(Refusal::CommandLine, std::format("{}: error: {}", input, policy.error()));
    auto choice = engineConfigFrom(arguments, context.features, context.limits, context.environment);
    if (!choice)
        return std::unexpected { choice.error() };
    applyDebugSetup(debugged, choice->config);
    auto const engine = api::Engine { choice->config };
    auto const config = componentApi::ComponentConfig {
        .features = componentFeaturesFor(ComponentHosting::Command),
        .limits = component::ComponentLimits { .maxComponentBytes = context.limits.maxModuleBytes },
        .debugger = debugged == nullptr ? nullptr : debugged->debugger
    };
    // Uncached: P8's tool cache keeps core modules, and P11's loader seam is synchronous (left for a later
    // task).
    auto loader = componentApi::EngineCoreModuleLoader { engine };
    auto validator = componentApi::EngineCoreModuleValidator { engine };
    auto component = componentApi::Component::load(engine, bytes, config, loader, validator);
    if (!component)
        return std::unexpected { componentLoadFailure(component.error(), input) };
    return LoadedComponent { .context = context,
                             .arguments = std::move(arguments),
                             .grants = std::move(*grants),
                             .policy = std::move(*policy),
                             .engine = engine,
                             .config = config,
                             .component = *component };
}

/// What a component is run with, each part made over those before it and destroyed before them.
struct PreparedComponent::Host
{
    /// @param loaded The component; it outlives the host.
    /// @param directory The key directory, opened before any grant.
    /// @param executor What the services' blocking calls run on.
    /// @param tls The client TLS context, made over @p executor.
    /// @param streams The guest's standard streams; none: the process's.
    Host(LoadedComponent const& loaded,
         ToolKeyDirectory directory,
         std::unique_ptr<wasi::BlockingExecutor> executor,
         std::shared_ptr<core::net::ITlsContext> tls,
         std::optional<core::net::StandardStreams> streams):
        keyDirectory { std::move(directory) },
        blocking { std::move(executor) },
        native { nativeServices(loaded, blocking->executor(), std::move(streams)) },
        recorder { loaded.arguments.isGiven(VerbOption::WasiCallLog) ? &log : nullptr },
        services { native->services(recorder) },
        network { *loaded.context.environment.loop, services.resolver, loaded.policy, std::move(tls) },
        http { network.services() }
    {
    }

    ToolKeyDirectory keyDirectory;                    ///< What no grant may cover.
    std::unique_ptr<wasi::BlockingExecutor> blocking; ///< Where blocking calls run.
    std::unique_ptr<wasi::NativeWasiServices> native; ///< The native services.
    wasi::CallLog log {};                             ///< What the guest reached.
    wasi::ICallRecorder* recorder;                    ///< Fills the log; null: nobody asked for one.
    wasi::WasiServices services;                      ///< The WASI services.
    wasi::WasiLimits limits {};                       ///< Their caps.
    wasi::http::ComponentNetwork network;             ///< The network of wasi:http.
    wasi::http::WasiHttpServices http;                ///< The wasi:http host's services.
};

PreparedComponent::PreparedComponent(std::unique_ptr<LoadedComponent> loaded,
                                     std::unique_ptr<Host> host,
                                     std::unique_ptr<wasi::WasiContext> wasi) noexcept:
    _loaded { std::move(loaded) }, _host { std::move(host) }, _wasi { std::move(wasi) }
{
}

PreparedComponent::PreparedComponent(PreparedComponent&&) noexcept = default;
PreparedComponent::~PreparedComponent() = default;

core::async::Task<std::expected<PreparedComponent, Failure>> PreparedComponent::prepare(
    LoadedComponent given, std::optional<core::net::StandardStreams> streams)
{
    auto loaded = std::make_unique<LoadedComponent>(std::move(given));
    auto const& context = loaded->context;
    auto const& input = loaded->arguments.input;
    if (!exportsInterface(loaded->component, wasi::CommandInterface)
        && exportsInterface(loaded->component, ServiceInterface))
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
    wasi::requireStoreOnLoopThread(*context.environment.loop);
    auto blocking = wasi::BlockingExecutor::defaultPool();
    auto tls = co_await clientTlsFor(context, loaded->arguments, &blocking->executor());
    if (!tls)
        co_return std::unexpected { std::move(tls.error()) };
    auto host = std::make_unique<Host>(
        *loaded, std::move(*keyDirectory), std::move(blocking), std::move(*tls), std::move(streams));
    auto const guard =
        wasi::policy::KeyDirectoryGuard { context.environment.fileSystem, *host->keyDirectory.handle };
    auto made =
        co_await wasi::WasiContext::create(host->services, std::move(loaded->grants), host->limits, &guard);
    if (!made)
        co_return std::unexpected { setupFailure(made.error(), input, host->keyDirectory) };
    co_return PreparedComponent { std::move(loaded), std::move(host), std::move(*made) };
}

core::async::Task<GuestOutcome> PreparedComponent::drive(ITurnHook* turns)
{
    auto const& context = _loaded->context;
    auto const& arguments = _loaded->arguments;
    auto* const loop = context.environment.loop;
    auto const spawnedBefore = loop->spawnedCount();
    auto outcome = co_await runInStore(StoreRun { .input = arguments.input,
                                                  .engine = &_loaded->engine,
                                                  .config = &_loaded->config,
                                                  .component = &_loaded->component,
                                                  .services = &_host->services,
                                                  .limits = &_host->limits,
                                                  .http = &_host->http,
                                                  .recorder = _host->recorder,
                                                  .loop = loop,
                                                  .turns = turns },
                                       std::move(_wasi));
    // The store is gone, and with it every stream end: the pumps it spawned on the loop end on their own, and
    // must before the services they read and write go.
    auto const deadline = loop->clock().now() + PumpDrainDeadline;
    // A pump that the guest's last turn started is posted to the loop, and counts from its next turn on.
    co_await wasi::turnOf(loop);
    while (loop->spawnedCount() > spawnedBefore && loop->clock().now() < deadline)
        co_await loop->delay(PumpDrainPoll);
    if (turns != nullptr && loop->spawnedCount() > spawnedBefore)
        turns->streamsGivenUp();
    if (auto const& logPath = arguments.option(VerbOption::WasiCallLog))
        if (auto written = writeCallLog(context, *logPath, _host->log); !written && outcome)
            outcome = std::unexpected { std::move(written.error()) };
    co_return outcome;
}

core::async::Task<GuestOutcome> runComponent(VerbContext context,
                                             VerbArguments arguments,
                                             std::vector<std::byte> bytes)
{
    auto loaded = loadComponent(context, std::move(arguments), bytes);
    if (!loaded)
        co_return std::unexpected { std::move(loaded.error()) };
    if (loaded->arguments.isGiven(VerbOption::PrepareOnly))
        co_return GuestEnd {};
    auto prepared = co_await PreparedComponent::prepare(std::move(*loaded));
    if (!prepared)
        co_return std::unexpected { std::move(prepared.error()) };
    co_return co_await prepared->drive(nullptr);
}

} // namespace isoline::cli
