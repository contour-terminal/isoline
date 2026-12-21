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
#include <isoline/cli/EngineChoice.hpp>
#include <isoline/cli/GrantOptions.hpp>
#include <isoline/cli/ToolCache.hpp>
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
#include <isoline/wasi/policy/KeyDirectoryGuard.hpp>

namespace isoline::cli
{

namespace
{
    namespace componentApi = component::api;

    /// The export a wasi:cli/command component runs by (D10).
    constexpr auto RunExport = std::string_view { "wasi:cli/run@0.3.2#run" };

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

    /// The gated features a component `run` takes beyond WASI 0.3's own: the async built-ins and stackful
    /// lifts a toolchain's async guests use, and error contexts. Adding one is adding a row.
    constexpr auto RunFeatureRows = std::to_array<component::ComponentFeature>({
        component::ComponentFeature::MoreAsyncBuiltins,
        component::ComponentFeature::StackfulAsync,
        component::ComponentFeature::ErrorContext,
    });

    /// WASI 0.3's features and RunFeatureRows.
    [[nodiscard]] constexpr component::ComponentFeatureSet runFeatures() noexcept
    {
        auto features = component::ComponentFeatureSet::wasi03();
        for (auto const feature: RunFeatureRows)
            features = features.with(feature);
        return features;
    }

    /// What a refusal of an unsatisfied import adds for the packages this build does not implement (D13).
    struct UnimplementedPackageRow
    {
        std::string_view prefix; ///< The start of the import's name.
        std::string_view words;  ///< What the refusal adds.
    };

    /// wasi:sockets and wasi:http are P14b's.
    constexpr auto UnimplementedPackageRows = std::to_array<UnimplementedPackageRow>({
        { .prefix = "wasi:sockets/", .words = ": not implemented in this build" },
        { .prefix = "wasi:http/", .words = ": not implemented in this build" },
    });

    /// The longest the drive waits on the loop between two turns of a store that awaits the host.
    constexpr auto MaxHostWait = std::chrono::microseconds { 1000 };

    /// The first wait after a store found nothing ready; each further one doubles, up to MaxHostWait.
    constexpr auto FirstHostWait = std::chrono::microseconds { 16 };

    /// How many threads the store resumes in a row before the loop gets a turn.
    constexpr auto RunsPerLoopTurn = 64;

    /// The words of a grant's refusal (D9).
    struct GrantRefusalRow
    {
        wasi::GrantRefusal refusal; ///< Why.
        std::string_view words;     ///< What the diagnostic says of it.
    };

    /// One row per GrantRefusal.
    constexpr auto GrantRefusalRows = std::to_array<GrantRefusalRow>({
        { .refusal = wasi::GrantRefusal::IsKeyDirectory, .words = "it is the key directory" },
        { .refusal = wasi::GrantRefusal::ContainsKeyDirectory, .words = "it contains the key directory" },
        { .refusal = wasi::GrantRefusal::InsideKeyDirectory, .words = "it lies inside the key directory" },
        { .refusal = wasi::GrantRefusal::IdentityUnavailable,
          .words = "the file system cannot tell whether it holds the key directory" },
    });

    /// The words of @p refusal.
    [[nodiscard]] std::string_view wordsOf(wasi::GrantRefusal refusal)
    {
        auto const row = std::ranges::find(GrantRefusalRows, refusal, &GrantRefusalRow::refusal);
        return row == GrantRefusalRows.end() ? std::string_view { "refused" } : row->words;
    }

    /// The failure of a WASI context that could not be made.
    [[nodiscard]] Failure setupFailure(wasi::WasiSetupError const& error,
                                       std::string_view input,
                                       ToolKeyDirectory const& keyDirectory)
    {
        auto const message = wasi::messageOf(error.failure);
        switch (error.failure)
        {
            case wasi::WasiSetupFailure::GrantRefused:
                return Failure { .refusal = Refusal::GrantRefused,
                                 .message = std::format(
                                     "{}: error: {} {}: {} ({})",
                                     input,
                                     message,
                                     error.subject,
                                     wordsOf(error.refusal.value_or(wasi::GrantRefusal::IdentityUnavailable)),
                                     core::pathToUtf8(keyDirectory.path)) };
            case wasi::WasiSetupFailure::PreopenFailed:
                return Failure { .refusal = Refusal::GrantRefused,
                                 .message =
                                     std::format("{}: error: {} {}: {}",
                                                 input,
                                                 message,
                                                 error.subject,
                                                 error.cause ? error.cause->toString() : std::string {}) };
            case wasi::WasiSetupFailure::TooManyPreopens:
            case wasi::WasiSetupFailure::ArgumentsTooLarge:
            case wasi::WasiSetupFailure::EnvironmentTooLarge:
                return Failure { .refusal = Refusal::CommandLine,
                                 .message =
                                     std::format("{}: error: {} ({})", input, message, error.subject) };
            case wasi::WasiSetupFailure::StandardStreamsFailed:
            case wasi::WasiSetupFailure::FileSystemFailed: break;
        }
        return Failure { .refusal = Refusal::HostFailure,
                         .message = std::format("{}: error: {}: {}", input, message, error.subject) };
    }

    /// The failure of an instantiation the store refused.
    [[nodiscard]] Failure instantiateRefusal(componentApi::InstantiateComponentError const& error,
                                             std::string_view input)
    {
        auto const unimplemented = [](std::string_view name) {
            auto const row = std::ranges::find_if(UnimplementedPackageRows,
                                                  [name](UnimplementedPackageRow const& candidate) {
                                                      return name.starts_with(candidate.prefix);
                                                  });
            return row == UnimplementedPackageRows.end() ? std::string_view {} : row->words;
        };
        return std::visit(
            core::Overloaded {
                [&](componentApi::UnsatisfiedImport const& import) {
                    return Failure { .refusal = Refusal::ImportsUnprovided,
                                     .message = std::format("{}: error: unsatisfied import `{}`{}",
                                                            input,
                                                            import.name,
                                                            unimplemented(import.name)) };
                },
                [&](componentApi::ImportTypeMismatch const& import) {
                    return Failure { .refusal = Refusal::ImportsUnprovided,
                                     .message = std::format("{}: error: import `{}` is not of the type this "
                                                            "build provides: {}",
                                                            input,
                                                            import.name,
                                                            import.detail) };
                },
                [&](component::runtime::InstantiationFailure const& failure) {
                    if (auto const* const trap = std::get_if<component::canonical::Trap>(&failure.detail))
                        return Failure { .refusal = Refusal::Trapped,
                                         .message = std::format("{}: trap: {}", input, trap->message()) };
                    if (failure.kind == component::runtime::InstantiationFailureKind::HostMemoryExhausted)
                        return Failure { .refusal = Refusal::OutOfMemory,
                                         .message = std::format("{}: error: out of memory", input) };
                    return Failure { .refusal = Refusal::EngineRefused,
                                     .message = std::format("{}: error: the component cannot be instantiated",
                                                            input) };
                },
                [&](auto const& /*internal*/) {
                    return Failure { .refusal = Refusal::InternalError,
                                     .message =
                                         std::format("{}: error: internal error: the instantiation was "
                                                     "refused",
                                                     input) };
                },
            },
            error);
    }

    /// How driving a call ended.
    enum class DriveState : uint8_t
    {
        Resolved, ///< The call resolved: returned, cancelled, or failed with its store.
        Failed,   ///< A turn of the store failed (DriveEnd::failure).
        Stuck,    ///< The call runs, and nothing can move it on: the guest waits for nothing.
    };

    /// How driving a call ended, and the failure of a Failed one.
    struct DriveEnd
    {
        DriveState state = DriveState::Resolved;                    ///< How.
        std::optional<componentApi::ComponentCallError> failure {}; ///< What a turn of the store failed with.
    };

    /// How long the run waits, after its store is gone, for the pumps it spawned on the loop to end.
    constexpr auto PumpDrainDeadline = std::chrono::seconds { 5 };

    /// Turns the store's loop until @p call resolves, giving the event loop a turn whenever the store awaits
    /// the host (its completions arrive there) and every RunsPerLoopTurn threads it resumed. P12 has no wake
    /// of the event loop on a host completion yet, so a store that awaits the host is polled, at most every
    /// MaxHostWait. Runs on the loop's thread: the WASI host's resumptions are the store's there
    /// (requireStoreOnLoopThread()).
    [[nodiscard]] core::async::Task<DriveEnd> driveCall(core::net::EventLoop* loop,
                                                        componentApi::ComponentStore* store,
                                                        componentApi::PendingCall const* call)
    {
        auto wait = std::chrono::microseconds { 0 };
        auto runs = 0;
        while (call->state() == componentApi::PendingState::Running)
        {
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

    /// The outcome of a call that failed: the guest's exit status where it asked for one, else the failure.
    [[nodiscard]] std::expected<void, Failure> failedOutcome(componentApi::ComponentCallError const& error,
                                                             wasi::WasiContext const& wasi,
                                                             std::string_view input,
                                                             std::optional<ExitCode>* status)
    {
        if (auto const request = wasi.exitRequest())
        {
            *status = ExitCode { request->code };
            return {};
        }
        switch (error.failure)
        {
            case componentApi::ComponentCallFailure::Trap:
            case componentApi::ComponentCallFailure::Interrupted:
                return fail(Refusal::Trapped, std::format("{}: trap: {}", input, error.message()));
            case componentApi::ComponentCallFailure::HostFailure:
                return fail(Refusal::HostFailure, std::format("isoline: host failure: {}", error.message()));
            default: break;
        }
        return fail(Refusal::HostFailure, std::format("isoline: host failure: {}", error.message()));
    }

    /// Writes the WASI functions a run reached to @p path (`--wasi-call-log`).
    [[nodiscard]] std::expected<void, Failure> writeCallLog(VerbContext const& context,
                                                            std::string_view path,
                                                            wasi::CallLog const& log)
    {
        auto const lines = log.lines();
        auto const bytes = std::span { reinterpret_cast<std::byte const*>(lines.data()), lines.size() };
        if (!context.files.write(path, bytes))
            return fail(Refusal::Unwritable, std::format("{}: error: cannot write the call log", path));
        return {};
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
        wasi::ICallRecorder* recorder;               ///< Sees every call; none when null.
        core::net::EventLoop* loop;                  ///< Where the store is driven.
        std::optional<ExitCode>* status;             ///< Where the guest's exit status goes.
    };

    /// The outcome of a `run` that returned: its result's exit status, or the exit the guest asked for.
    [[nodiscard]] std::expected<void, Failure> returnedOutcome(componentApi::PendingCall& call,
                                                               wasi::WasiContext const& wasi,
                                                               std::optional<ExitCode>* status)
    {
        if (auto results = call.takeResults(); results && results->rootCount() == 1)
        {
            auto const caseIndex = results->root(0).caseIndex();
            auto const row = std::ranges::find(RunResultRows, caseIndex, &RunResultRow::caseIndex);
            *status = row == RunResultRows.end() ? ExitCode { 1 } : row->status;
            return {};
        }
        if (auto const request = wasi.exitRequest())
        {
            *status = ExitCode { request->code };
            return {};
        }
        return fail(Refusal::HostFailure,
                    std::format("isoline: host failure: {} returned no result", RunExport));
    }

    /// Instantiates the component in a store holding @p wasiContext over the WASI host's linker, and calls
    /// its `run` to its end, on the loop's thread. The store, and everything of it, ends with the task.
    [[nodiscard]] core::async::Task<std::expected<void, Failure>> runInStore(
        StoreRun run, std::unique_ptr<wasi::WasiContext> wasiContext)
    {
        auto const input = run.input;
        auto const* const wasi = wasiContext.get();
        auto const host = wasi::WasiHost { *run.services, *run.limits };
        auto linker = componentApi::Linker { *run.config };
        if (auto const defined = host.define(linker); !defined)
            co_return fail(Refusal::InternalError,
                           std::format("{}: error: internal error: the WASI host cannot be defined", input));
        auto const thread = run.engine->prepareThread();
        if (!thread)
            co_return fail(
                Refusal::EngineRefused,
                std::format("{}: error: the engine cannot run here: this thread cannot be prepared", input));
        auto const allocator = run.engine->defaultMemoryAllocator();
        auto store =
            componentApi::ComponentStore { *run.engine, *allocator, *run.config, std::move(wasiContext) };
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
            co_return fail(
                Refusal::InternalError,
                std::format("{}: error: internal error: {}", input, callArguments.error().message()));
        auto const built = callArguments->finish();
        if (!built)
            co_return fail(Refusal::NotACommand,
                           std::format("{}: error: not a wasi:cli/command component: {} takes arguments",
                                       input,
                                       RunExport));
        recordRunExport(run.recorder);
        auto pending = store.callAsync(**function, *built);
        if (!pending)
            co_return failedOutcome(pending.error(), *wasi, input, run.status);
        auto const end = co_await driveCall(run.loop, &store, &*pending);
        switch (end.state)
        {
            case DriveState::Failed:
                if (end.failure)
                    co_return failedOutcome(*end.failure, *wasi, input, run.status);
                break;
            case DriveState::Stuck:
                co_return fail(
                    Refusal::HostFailure,
                    std::format("isoline: host failure: {} waits for nothing that can happen", RunExport));
            case DriveState::Resolved: break;
        }
        if (pending->state() != componentApi::PendingState::Returned)
            co_return failedOutcome(componentApi::ComponentCallError {}, *wasi, input, run.status);
        co_return returnedOutcome(*pending, *wasi, run.status);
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
    auto const choice = engineConfigFrom(arguments, context.features, context.limits, context.environment);
    if (!choice)
        co_return std::unexpected { choice.error() };
    auto const engine = api::Engine { choice->config };
    auto const config = componentApi::ComponentConfig {
        .features = runFeatures(),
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

    // The key directory first, created where missing, so that no grant can cover a key that does not exist
    // yet.
    auto keyDirectory = co_await openToolKeyDirectory(context.environment);
    if (!keyDirectory)
        co_return std::unexpected { keyUnavailable(keyDirectory.error(), input) };

    // The store's thread is the loop's (Task 17 ruling): the verb runs on it, and drives the store there.
    wasi::requireStoreOnLoopThread(*loop);
    auto blocking = core::async::ThreadPoolExecutor { WasiBlockingThreads };
    auto native = wasi::makeNativeWasiServices(*loop, blocking, context.environment.fileSystem);
    auto log = wasi::CallLog {};
    auto const& logPath = arguments.option(VerbOption::WasiCallLog);
    auto* const recorder = logPath ? &log : nullptr;
    auto const services = native->services(recorder);
    auto const limits = wasi::WasiLimits {};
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
                                                  .recorder = recorder,
                                                  .loop = loop,
                                                  .status = status },
                                       std::move(*made));
    // The store is gone, and with it every stream end: the pumps it spawned on the loop end on their own, and
    // must before the services they read and write go.
    auto const deadline = loop->clock().now() + PumpDrainDeadline;
    while (loop->spawnedCount() > spawnedBefore && loop->clock().now() < deadline)
        co_await loop->delay(MaxHostWait);
    if (logPath)
        if (auto written = writeCallLog(context, *logPath, log); !written && outcome)
            outcome = std::unexpected { std::move(written.error()) };
    co_return outcome;
}

} // namespace isoline::cli
