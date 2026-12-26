// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ComponentRun.hpp>

#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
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
#include <isoline/wasi/CallRecorder.hpp>
#include <isoline/wasi/NativeWasiServices.hpp>
#include <isoline/wasi/StoreThread.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/generated/BoundFunctions.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/policy/KeyDirectoryGuard.hpp>

namespace isoline::cli
{

namespace
{
    namespace componentApi = component::api;

    /// The export a wasi:cli/command component runs by (D10).
    constexpr auto RunExport = std::string_view { "wasi:cli/run@0.3.2#run" };

    /// The start of the name of the interface a wasi:cli/command component exports.
    constexpr auto CommandInterface = std::string_view { "wasi:cli/run@" };

    /// The start of the name of the interface a wasi:http service exports, which `serve` runs (P14b D9).
    constexpr auto ServiceInterface = std::string_view { "wasi:http/handler@" };

    /// The run export as the bound-function table spells it, which the call log records.
    constexpr auto RunExportPath = std::string_view { "wasi:cli/run#run" };

    /// The threads the WASI services' blocking calls run on: a blocking read of standard input holds one for
    /// as long as nobody types (core::net::openStandardStreams() asks for two at least).
    constexpr auto WasiBlockingThreads = std::size_t { 2 };

    /// What `run`'s result case exits with (D10): one row per case of `result`.
    struct RunResultRow
    {
        uint32_t caseIndex; ///< The case of `result` the guest returned.
        ExitCode status;    ///< The process's exit status.
    };

    /// `ok` is 0, `err` is 1.
    constexpr auto RunResultRows = std::to_array<RunResultRow>({
        { .caseIndex = 0, .status = ExitCode::Success },
        { .caseIndex = 1, .status = ExitCode { 1 } },
    });

    /// The longest the drive waits on the loop between two turns of a store that awaits the host.
    constexpr auto MaxHostWait = std::chrono::microseconds { 1000 };

    /// The first wait after a store found nothing ready; each further one doubles, up to MaxHostWait.
    constexpr auto FirstHostWait = std::chrono::microseconds { 16 };

    /// How many threads the store resumes in a row before the loop gets a turn.
    constexpr auto RunsPerLoopTurn = 64;

    /// How driving a call ended.
    enum class DriveState : uint8_t
    {
        Resolved, ///< The call resolved: returned, cancelled, or failed with its store.
        Failed,   ///< A turn of the store failed (DriveEnd::failure).
        Stuck,    ///< The call runs, and nothing can move it on: the guest waits for nothing.
        Stopped,  ///< The hook ended the guest.
    };

    /// How driving a call ended, and the failure of a Failed one.
    struct DriveEnd
    {
        DriveState state = DriveState::Resolved;                    ///< How.
        std::optional<componentApi::ComponentCallError> failure {}; ///< What a turn of the store failed with.
    };

    /// How long the run waits, after its store is gone, for the pumps it spawned on the loop to end.
    constexpr auto PumpDrainDeadline = std::chrono::seconds { 5 };

    /// Turns the store's loop until @p call resolves or @p turns ends the guest, giving the event loop a turn
    /// whenever the store awaits the host (its completions arrive there) and every RunsPerLoopTurn threads it
    /// resumed. P12 has no wake of the event loop on a host completion yet, so a store that awaits the host
    /// is polled, at most every MaxHostWait. Runs on the loop's thread: the WASI host's resumptions are the
    /// store's there (requireStoreOnLoopThread()).
    [[nodiscard]] core::async::Task<DriveEnd> driveCall(core::net::EventLoop* loop,
                                                        componentApi::ComponentStore* store,
                                                        componentApi::PendingCall const* call,
                                                        ITurnHook* turns)
    {
        auto wait = std::chrono::microseconds { 0 };
        auto runs = 0;
        while (call->state() == componentApi::PendingState::Running)
        {
            if (askBetweenTurns(turns) == Turn::End)
                co_return DriveEnd { .state = DriveState::Stopped };
            auto const ticked = store->tick();
            if (!ticked)
                co_return DriveEnd { .state = DriveState::Failed, .failure = ticked.error() };
            switch (*ticked)
            {
                case componentApi::TickResult::Ran:
                    wait = std::chrono::microseconds { 0 };
                    if (++runs < RunsPerLoopTurn)
                        continue;
                    runs = 0;
                    co_await loop->delay(std::chrono::microseconds { 0 });
                    continue;
                case componentApi::TickResult::AwaitingHost:
                    co_await loop->delay(wait);
                    wait = std::min(std::max(wait * 2, FirstHostWait), MaxHostWait);
                    continue;
                case componentApi::TickResult::Idle: co_return DriveEnd { .state = DriveState::Stuck };
            }
        }
        co_return DriveEnd {};
    }

    /// Records the run export as reached, as the generated export binder would (D11).
    void recordRunExport(wasi::ICallRecorder* recorder)
    {
        if (recorder == nullptr)
            return;
        auto const functions = wasi::generated::boundFunctions();
        auto const found =
            std::ranges::find_if(functions, [](componentApi::typed::BoundFunction const& function) {
                return function.path == RunExportPath
                       && function.direction == componentApi::typed::BindingDirection::Export;
            });
        if (found != functions.end())
            recorder->reached(*found);
    }

    /// @param status What the guest exits with.
    /// @return The end of a guest that came to it by itself.
    [[nodiscard]] GuestEnd finished(ExitCode status) noexcept
    {
        return GuestEnd { .kind = GuestEndKind::Finished, .status = status };
    }

    /// The outcome of a call that failed: the guest's exit status where it asked for one, else the failure.
    [[nodiscard]] GuestOutcome failedOutcome(componentApi::ComponentCallError const& error,
                                             wasi::WasiContext const& wasi,
                                             std::string_view input)
    {
        if (auto const request = wasi.exitRequest())
            return finished(ExitCode { request->code });
        using enum componentApi::ComponentCallFailure;
        if (error.failure == Trap || error.failure == Interrupted)
            return fail(Refusal::Trapped, std::format("{}: trap: {}", input, error.message()));
        // A host function's failure, or a refusal of the call itself.
        // uncovered-begin(call-failed-untrapped)
        return fail(Refusal::HostFailure, std::format("isoline: host failure: {}", error.message()));
        // uncovered-end(call-failed-untrapped)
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

    /// The outcome of a `run` that returned: its result's exit status, or the exit the guest asked for.
    [[nodiscard]] GuestOutcome returnedOutcome(componentApi::PendingCall& call, wasi::WasiContext const& wasi)
    {
        if (auto results = call.takeResults(); results && results->rootCount() == 1)
        {
            auto const caseIndex = results->root(0).caseIndex();
            auto const row = std::ranges::find(RunResultRows, caseIndex, &RunResultRow::caseIndex);
            return finished(row == RunResultRows.end() ? ExitCode { 1 } : row->status);
        }
        // wasi:cli/exit ends the call (RunComponent.noResult): a `run` that asked to exit does not return.
        if (auto const request = wasi.exitRequest())
            // uncovered-begin(exit-then-returned)
            return finished(ExitCode { request->code });
        // uncovered-end(exit-then-returned)
        return fail(Refusal::HostFailure,
                    std::format("isoline: host failure: {} returned no result", RunExport));
    }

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
        if (!instance)
            co_return std::unexpected { instantiateRefusal(instance.error(), input) };
        auto const function = instance->function(RunExport);
        if (!function || !*function)
            co_return fail(Refusal::NotACommand,
                           std::format("{}: error: not a wasi:cli/command component: it exports no {}",
                                       input,
                                       RunExport));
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
                                       RunExport));
        if (askBetweenTurns(run.turns) == Turn::End)
            co_return GuestEnd { .kind = GuestEndKind::Stopped };
        recordRunExport(run.recorder);
        auto pending = store.callAsync(**function, *built);
        if (!pending)
            co_return failedOutcome(pending.error(), *wasi, input);
        auto const end = co_await driveCall(run.loop, &store, &*pending, run.turns);
        switch (end.state)
        {
            case DriveState::Failed:
                co_return failedOutcome(
                    end.failure.value_or(componentApi::ComponentCallError {}), *wasi, input);
            case DriveState::Stopped: co_return GuestEnd { .kind = GuestEndKind::Stopped };
            case DriveState::Stuck:
                co_return fail(
                    Refusal::HostFailure,
                    std::format("isoline: host failure: {} waits for nothing that can happen", RunExport));
            case DriveState::Resolved: break;
        }
        if (pending->state() != componentApi::PendingState::Returned)
            // uncovered-begin(resolved-unreturned)
            co_return failedOutcome(componentApi::ComponentCallError {}, *wasi, input);
        // uncovered-end(resolved-unreturned)
        co_return returnedOutcome(*pending, *wasi);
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
         std::unique_ptr<core::async::ThreadPoolExecutor> executor,
         std::shared_ptr<core::net::ITlsContext> tls,
         std::optional<core::net::StandardStreams> streams):
        keyDirectory { std::move(directory) },
        blocking { std::move(executor) },
        native { nativeServices(loaded, *blocking, std::move(streams)) },
        recorder { loaded.arguments.isGiven(VerbOption::WasiCallLog) ? &log : nullptr },
        services { native->services(recorder) },
        network { *loaded.context.environment.loop, services.resolver, loaded.policy, std::move(tls) },
        http { network.services() }
    {
    }

    ToolKeyDirectory keyDirectory;                             ///< What no grant may cover.
    std::unique_ptr<core::async::ThreadPoolExecutor> blocking; ///< Where blocking calls run.
    std::unique_ptr<wasi::NativeWasiServices> native;          ///< The native services.
    wasi::CallLog log {};                                      ///< What the guest reached.
    wasi::ICallRecorder* recorder;                             ///< Fills the log; null: nobody asked for one.
    wasi::WasiServices services;                               ///< The WASI services.
    wasi::WasiLimits limits {};                                ///< Their caps.
    ComponentNetwork network;                                  ///< The network of wasi:http.
    wasi::http::WasiHttpServices http;                         ///< The wasi:http host's services.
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
    if (!exportsInterface(loaded->component, CommandInterface)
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
    auto blocking = std::make_unique<core::async::ThreadPoolExecutor>(WasiBlockingThreads);
    auto tls = co_await clientTlsFor(context, loaded->arguments, blocking.get());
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
    while (loop->spawnedCount() > spawnedBefore && loop->clock().now() < deadline)
        co_await loop->delay(MaxHostWait);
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
