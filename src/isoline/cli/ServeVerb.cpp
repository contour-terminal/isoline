// SPDX-License-Identifier: Apache-2.0
#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/Sockets.hpp>
#include <core/net/TerminationRequests.hpp>
#include <core/platform/Clock.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/cli/ComponentSupport.hpp>
#include <isoline/cli/EngineChoice.hpp>
#include <isoline/cli/GrantOptions.hpp>
#include <isoline/cli/NetworkOptions.hpp>
#include <isoline/cli/RequestWatchdog.hpp>
#include <isoline/cli/ServeBounds.hpp>
#include <isoline/cli/ServeLifecycle.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/Bindings.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/wasi/BlockingExecutor.hpp>
#include <isoline/wasi/CallRecorder.hpp>
#include <isoline/wasi/NativeWasiServices.hpp>
#include <isoline/wasi/StoreThread.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/http/ComponentNetwork.hpp>
#include <isoline/wasi/http/HostService.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/policy/KeyDirectoryGuard.hpp>

// `isoline serve` (P14b D9, Task 15): a wasi:http/service component, a store per request, until the operator
// asks the process to end; the lifecycle itself is ServeLifecycle's.
namespace isoline::cli
{

namespace
{
    namespace componentApi = component::api;

    /// The start of the name of the interface a service exports (D9).
    constexpr auto ServiceInterface = std::string_view { "wasi:http/handler@" };

    /// How long the serve waits, once it drained, for the flows its stores spawned on the loop to end.
    constexpr auto PumpDrainDeadline = std::chrono::seconds { 5 };

    /// How often it looks while it waits.
    constexpr auto PumpDrainPoll = std::chrono::milliseconds { 1 };

    /// The words of a TerminationSetupError.
    [[nodiscard]] std::string_view wordsOf(core::net::TerminationSetupError error) noexcept
    {
        switch (error)
        {
            case core::net::TerminationSetupError::AlreadyHandled:
                return "another handler holds SIGINT or SIGTERM";
            case core::net::TerminationSetupError::SystemError: break;
        }
        return "the system refused the handler";
    }

    /// The URL @p address serves at, the port the one the listener got.
    [[nodiscard]] std::string urlOf(ListenAddress const& address, uint16_t port)
    {
        if (address.host.contains(':'))
            return std::format("http://[{}]:{}/", address.host, port);
        return std::format("http://{}:{}/", address.host, port);
    }

    /// What every store of a serve is made of; borrowed, outliving the stores.
    struct StoreParts
    {
        std::string_view input;                       ///< The component's path, for diagnostics.
        api::Engine const* engine;                    ///< The component's engine.
        api::IMemoryAllocator* allocator;             ///< Its memories' allocator.
        componentApi::ComponentConfig const* config;  ///< Its features and caps.
        componentApi::Component const* component;     ///< The component.
        componentApi::Linker const* linker;           ///< WASI and wasi:http, defined.
        wasi::WasiServices services;                  ///< Every store's services.
        wasi::Grants const* grants;                   ///< Every store's grants.
        wasi::WasiLimits const* limits;               ///< Their caps.
        wasi::policy::KeyDirectoryGuard const* guard; ///< What the grants are checked against.
        ToolKeyDirectory const* keyDirectory;         ///< The key directory, for a refusal's words.
    };

    /// Makes the lease of a store just made, before any code of the guest runs in it; empty: it has none.
    using MakeLease =
        std::function<std::shared_ptr<wasi::http::IRequestLease>(componentApi::ComponentStore&)>;

    /// A store with the service instantiated in it, over a fresh WasiContext of the grants.
    /// @param parts What it is made of.
    /// @param makeLease Its lease. The instantiation, which may run the guest, is a turn of it.
    [[nodiscard]] core::async::Task<std::expected<wasi::http::RequestStore, Failure>> makeStore(
        StoreParts parts, MakeLease makeLease)
    {
        auto context =
            co_await wasi::WasiContext::create(parts.services, *parts.grants, *parts.limits, parts.guard);
        if (!context)
            co_return std::unexpected { setupFailure(context.error(), parts.input, *parts.keyDirectory) };
        auto lease = std::shared_ptr<wasi::http::IRequestLease> {}; // Goes after the store.
        auto store = std::make_unique<componentApi::ComponentStore>(
            *parts.engine, *parts.allocator, *parts.config, std::move(*context));
        if (makeLease)
            lease = makeLease(*store);
        if (lease)
            lease->turnStarted();
        auto instance = store->instantiate(*parts.component, *parts.linker);
        if (lease)
            lease->turnEnded();
        if (!instance)
            co_return std::unexpected { instantiateRefusal(instance.error(), parts.input) };
        co_return wasi::http::RequestStore { .lease = std::move(lease),
                                             .store = std::move(store),
                                             .instance = std::move(*instance) };
    }

    /// Makes one store, to see that it can be made, and drops it.
    /// @param parts What it is made of.
    /// @return What its instances took (api::Limit::InstanceBytes), which every request's will.
    [[nodiscard]] core::async::Task<std::expected<uint64_t, Failure>> instanceBytesOf(StoreParts parts)
    {
        auto const made = co_await makeStore(parts, {});
        if (!made)
            co_return std::unexpected { made.error() };
        co_return made->store->used(api::Limit::InstanceBytes);
    }

    /// What every request's lease reaches: the watchdog and its clock, and the request deadline.
    struct LeaseParts
    {
        RequestWatchdog* watchdog;           ///< What interrupts the store at its deadline.
        core::platform::IClock const* clock; ///< The watchdog's clock.
        std::chrono::milliseconds timeout;   ///< `--request-timeout`.
    };

    /// Ties a request's store to its admission slot and its deadline (Task 16): armed for the request timeout
    /// when made, re-armed for the grace once the response ended, and, once the store is gone, disarmed and
    /// its slot released. The watchdog alone ends the store, the grace included: its clock stands still while
    /// another store holds the loop, which the loop's own does not.
    class ServeLease final: public wasi::http::IRequestLease
    {
      public:
        /// @param parts What it reaches.
        /// @param slot The request's.
        /// @param interrupter The store's.
        ServeLease(LeaseParts parts,
                   std::shared_ptr<AdmissionSlot> slot,
                   std::shared_ptr<api::Interrupter> interrupter):
            _parts { parts },
            _slot { std::move(slot) },
            _interrupter { std::move(interrupter) },
            _ticket { _parts.watchdog->arm(_parts.clock->now() + _parts.timeout, _interrupter) }
        {
        }

        ServeLease(ServeLease const&) = delete;
        ServeLease& operator=(ServeLease const&) = delete;
        ServeLease(ServeLease&&) = delete;
        ServeLease& operator=(ServeLease&&) = delete;

        ~ServeLease() override { _parts.watchdog->disarm(_ticket); }

        [[nodiscard]] wasi::http::GraceEnd graceEnd() const noexcept override
        {
            return wasi::http::GraceEnd::ByLease;
        }

        void responseEnded(std::chrono::milliseconds grace) noexcept override
        {
            _parts.watchdog->disarm(_ticket);
            try
            {
                _ticket = _parts.watchdog->arm(_parts.clock->now() + grace, _interrupter);
            }
            // Arming allocates a map node, which only a host out of memory refuses.
            catch (...)
            {
                // uncovered-begin(lease-rearm-fails)
                _interrupter->interrupt();
            }
            // uncovered-end(lease-rearm-fails)
        }

        void turnStarted() noexcept override
        {
            _turnTicket = _ticket;
            _parts.watchdog->turnStarted(_turnTicket);
        }

        void turnEnded() noexcept override { _parts.watchdog->turnEnded(_turnTicket); }

      private:
        LeaseParts _parts;
        std::shared_ptr<AdmissionSlot> _slot;
        std::shared_ptr<api::Interrupter> _interrupter;
        uint64_t _ticket;
        uint64_t _turnTicket = 0; ///< The ticket the turn in progress began with.
    };

    /// Has @p slot's admission count what @p store's WASI context leaves behind: the chunks of its streams,
    /// its queued output and its wasi:http objects, which what moves them keeps past the store; and the
    /// arguments of the host calls that still run.
    void leaveCounted(AdmissionSlot& slot, componentApi::ComponentStore& store)
    {
        auto call = componentApi::HostComponentContext { store };
        auto const& context = componentApi::typed::HostCall { call }.state<wasi::WasiContext>();
        for (auto const& budget: { context.streamBytes(), context.outputBytes(), context.httpBytes() })
            slot.leaves([held = std::weak_ptr<wasi::HostByteBudget const> { budget }] {
                auto const left = held.lock();
                return left == nullptr ? uint64_t { 0 } : uint64_t { left->held() };
            });
        slot.leaves([values = store.liveValues()] {
            auto const left = values.lock();
            return left == nullptr ? uint64_t { 0 } : left->live();
        });
    }

    /// A store per request (D9), each admitted first (503 when there is no room) and leased (Task 16). The
    /// admission slot is what a request's life is counted by: held from before its store is made until after
    /// it is gone, so none is left once the admission has neither slots held nor requests queued.
    class ServeStores final: public wasi::http::IRequestStoreFactory, public IServedStores
    {
      public:
        /// @param parts What every store is made of.
        /// @param leases What every lease reaches.
        /// @param admission Whether a request may have a store; outlives this.
        ServeStores(StoreParts parts, LeaseParts leases, ServeAdmission& admission) noexcept:
            _parts { parts }, _leases { leases }, _admission { &admission }
        {
        }

        [[nodiscard]] core::async::Task<std::expected<wasi::http::RequestStore, wasi::http::StoreRefusal>>
        create() override
        {
            auto admitted = co_await _admission->admit();
            if (!admitted)
                co_return std::unexpected { wasi::http::StoreRefusal { .status = 503, .reason = "no room" } };
            // Held here until the lease shares it: a request whose store cannot be made gives it back too.
            auto const slot = std::make_shared<AdmissionSlot>(std::move(*admitted));
            // The watchdog interrupts a store made past the drain's end at once.
            auto makeLease = MakeLease { [leases = _leases, slot](componentApi::ComponentStore& store) {
                leaveCounted(*slot, store);
                return std::make_shared<ServeLease>(leases, slot, store.interrupter());
            } };
            auto made = co_await makeStore(_parts, std::move(makeLease));
            if (!made)
                co_return std::unexpected { wasi::http::StoreRefusal {
                    .reason = std::move(made.error().message) } };
            co_return std::move(*made);
        }

        void drainWithin(std::chrono::milliseconds timeout) override
        {
            _admission->closeWithin(timeout);
            _leases.watchdog->endAt(_leases.clock->now() + timeout);
        }

        void end() override
        {
            _admission->close();
            _leases.watchdog->endNow();
        }

        [[nodiscard]] std::size_t count() const override { return _admission->live() + _admission->queued(); }

        [[nodiscard]] std::size_t interrupted() const override { return _leases.watchdog->ended(); }

      private:
        StoreParts _parts;
        LeaseParts _leases;
        ServeAdmission* _admission;
    };

    /// The services of a service's stores: the native ones, standard input at its end (the service world has
    /// none to read), its insecure randomness that of @p environment if it has one.
    [[nodiscard]] wasi::WasiServices serviceServices(wasi::WasiServices const& native,
                                                     core::net::IInputStream& input,
                                                     ToolEnvironment const& environment)
    {
        return wasi::WasiServices { .loop = native.loop,
                                    .blocking = native.blocking,
                                    .fileSystem = native.fileSystem,
                                    .pathPolicy = native.pathPolicy,
                                    .random = native.random,
                                    .insecureRandom = environment.insecureRandom != nullptr
                                                          ? *environment.insecureRandom
                                                          : native.insecureRandom,
                                    .wallClock = native.wallClock,
                                    .standardInput = input,
                                    .standardOutput = native.standardOutput,
                                    .standardError = native.standardError,
                                    .resolver = native.resolver,
                                    .sockets = native.sockets,
                                    .terminals = native.terminals,
                                    .recorder = native.recorder };
    }

    /// The admission bounds the command line asks for, waiting at most the head timeout, over stores of a
    /// size not known yet (forStoresOf()).
    [[nodiscard]] std::expected<AdmissionBounds, std::string> admissionBoundsFrom(
        VerbArguments const& arguments)
    {
        auto bounds = AdmissionBounds { .maxWait = core::http::HttpServerOptions {}.headTimeout };
        for (auto const& [option, field]:
             { std::pair { VerbOption::MaxConcurrentRequests, &bounds.maxConcurrent },
               std::pair { VerbOption::MaxQueuedRequests, &bounds.maxQueued } })
        {
            auto const text = arguments.value(option);
            auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), *field);
            if (text.empty() || error != std::errc {} || end != text.data() + text.size())
                return std::unexpected { std::format("--{} {}: not a count", rowOf(option).name, text) };
        }
        // parseVerbArguments() refuses a count below the option's minimum, 1 (VerbOptionRow::minimum).
        Require(bounds.maxConcurrent > 0);
        auto const budget = parseByteSize(arguments.value(VerbOption::MemoryBudget));
        if (!budget)
            return std::unexpected { std::format("--memory-budget {}", budget.error()) };
        bounds.memoryBudget = *budget;
        return bounds;
    }

    /// @p bounds over stores of @p perStoreBytes each, of which the budget must hold one.
    [[nodiscard]] std::expected<AdmissionBounds, std::string> forStoresOf(AdmissionBounds bounds,
                                                                          uint64_t perStoreBytes)
    {
        if (bounds.memoryBudget < perStoreBytes)
            return std::unexpected { std::format(
                "--memory-budget {}: below one request's worst case, {} bytes",
                bounds.memoryBudget,
                perStoreBytes) };
        bounds.perStoreBytes = perStoreBytes;
        return bounds;
    }

    /// The words of a serve's end.
    [[nodiscard]] std::string endWords(ServeEnd const& end)
    {
        return std::format(
            "isoline: {} requested: stopped serving ({} idle connections closed, {} closed at the "
            "drain timeout, {} stores interrupted)",
            core::net::toString(end.request),
            end.closedIdle,
            end.closedAtTimeout,
            end.interrupted);
    }

    /// Serves the component @p arguments names.
    Work serve(VerbContext context, VerbArguments arguments)
    {
        auto const& input = arguments.input;
        auto* const loop = context.environment.loop;
        auto const makeTermination = context.environment.terminationRequests;
        if (loop == nullptr || makeTermination == nullptr)
            co_return fail(
                Refusal::InternalError,
                std::format("{}: error: internal error: no event loop or termination requests", input));
        // First, so that a request that arrives while the component loads is kept, not the default action.
        auto termination = makeTermination(*loop);
        if (!termination)
            co_return fail(Refusal::HostFailure,
                           std::format("isoline: host failure: cannot receive termination requests: {}",
                                       wordsOf(termination.error())));

        auto grants = grantsFrom(arguments, context.environment.processEnvironment, input);
        if (!grants)
            co_return fail(Refusal::CommandLine, std::format("{}: error: {}", input, grants.error()));
        auto policy = networkPolicyFrom(arguments);
        if (!policy)
            co_return fail(Refusal::CommandLine, std::format("{}: error: {}", input, policy.error()));
        auto const listenAddress = parseListenAddress(arguments.value(VerbOption::Listen));
        if (!listenAddress)
            co_return fail(Refusal::CommandLine,
                           std::format("{}: error: --listen {}", input, listenAddress.error()));
        auto const lifecycle = serveLifecycleOptionsFrom(arguments);
        if (!lifecycle)
            co_return fail(Refusal::CommandLine, std::format("{}: error: {}", input, lifecycle.error()));
        auto const requestTimeout = parseDuration(arguments.value(VerbOption::RequestTimeout));
        if (!requestTimeout)
            co_return fail(Refusal::CommandLine,
                           std::format("{}: error: --request-timeout {}", input, requestTimeout.error()));
        auto const grace = parseDuration(arguments.value(VerbOption::PostResponseGrace));
        if (!grace)
            co_return fail(Refusal::CommandLine,
                           std::format("{}: error: --post-response-grace {}", input, grace.error()));

        auto const maxBytes = readLimitOf(input, context);
        auto read = inputOf(co_await context.files.read(input, maxBytes), input, maxBytes);
        if (!read)
            co_return std::unexpected { std::move(read).error() };
        if (!isBinary(*read))
        {
            auto compiled =
                compiledText(std::string_view { reinterpret_cast<char const*>(read->data()), read->size() },
                             context,
                             input);
            if (!compiled)
                co_return std::unexpected { std::move(compiled).error() };
            read = std::move(*compiled);
        }
        if (formatOf(*read).kind != BinaryKind::Component)
            co_return fail(
                Refusal::NotAService,
                std::format("{}: error: not a wasi:http/service component: it is a core module", input));
        // Every request's store under serve's own limits (ServeLimitRows, Task 16), which the engine is
        // chosen for: its native stack covers them in the deterministic mode.
        auto componentLimits =
            component::ComponentLimits { .maxComponentBytes = context.limits.maxModuleBytes };
        auto storeLimits = runtime::StoreLimits {};
        auto limits = wasi::WasiLimits {};
        applyServeLimits(componentLimits, storeLimits, limits);
        auto const choice =
            engineConfigFrom(arguments, context.features, context.limits, context.environment, storeLimits);
        if (!choice)
            co_return std::unexpected { choice.error() };
        auto const& engineConfig = choice->config;
        // A budget no component fits is refused before the component is loaded: the least any store may take.
        auto const asked = admissionBoundsFrom(arguments).and_then([&](AdmissionBounds const& bounds) {
            return forStoresOf(bounds,
                               worstCaseStoreBytes(componentLimits, engineConfig, limits, GuestUse {}));
        });
        if (!asked)
            co_return fail(Refusal::CommandLine, std::format("{}: error: {}", input, asked.error()));
        auto const engine = api::Engine { engineConfig };
        auto const config = componentApi::ComponentConfig { .features = admittedComponentFeatures(),
                                                            .limits = componentLimits };
        auto loader = componentApi::EngineCoreModuleLoader { engine };
        auto validator = componentApi::EngineCoreModuleValidator { engine };
        auto component = componentApi::Component::load(engine, *read, config, loader, validator);
        if (!component)
            co_return std::unexpected { componentLoadFailure(component.error(), input) };
        if (!exportsInterface(*component, ServiceInterface))
            co_return fail(Refusal::NotAService,
                           std::format("{}: error: not a wasi:http/service component: it exports no {}",
                                       input,
                                       ServiceInterface));
        // Only now: a component pays for the GC heap and exceptions only where its modules can use them.
        auto use = guestUseOf(component->coreModules());
        auto const boundsFor = [&](GuestUse const& guest) {
            return forStoresOf(*asked, worstCaseStoreBytes(componentLimits, engineConfig, limits, guest));
        };
        if (auto const fits = boundsFor(use); !fits)
            co_return fail(Refusal::CommandLine, std::format("{}: error: {}", input, fits.error()));

        auto keyDirectory = co_await openToolKeyDirectory(context.environment);
        if (!keyDirectory)
            co_return std::unexpected { keyUnavailable(keyDirectory.error(), input) };

        // Every store runs on the loop's thread, the verb's.
        wasi::requireStoreOnLoopThread(*loop);
        auto const thread = engine.prepareThread();
        if (!thread)
            // uncovered-begin(thread-unprepared)
            co_return fail(
                Refusal::EngineRefused,
                std::format("{}: error: the engine cannot run here: this thread cannot be prepared", input));
        // uncovered-end(thread-unprepared)
        auto const blocking = wasi::BlockingExecutor::defaultPool();
        auto tls = co_await clientTlsFor(context, arguments, &blocking->executor());
        if (!tls)
            co_return std::unexpected { std::move(tls.error()) };
        auto native = wasi::makeNativeWasiServices(*loop,
                                                   blocking->executor(),
                                                   context.environment.fileSystem,
                                                   wasi::NativeNetworkOptions { .policy = *policy });
        auto const& logPath = arguments.option(VerbOption::WasiCallLog);
        // Written as it grows: a serve ended by a termination it never hears still leaves what it reached.
        auto log = std::optional<WrittenCallLog> {};
        if (logPath)
            log.emplace(context.files, std::string { *logPath });
        auto closedInput = ClosedStandardInput {};
        auto const services =
            serviceServices(native->services(log ? &*log : nullptr), closedInput, context.environment);
        auto network =
            wasi::http::ComponentNetwork { *loop, services.resolver, std::move(*policy), std::move(*tls) };
        auto const host = wasi::WasiHost { services, limits };
        auto const http = wasi::http::WasiHttp { host, network.services() };
        auto linker = componentApi::Linker { config };
        if (auto const defined = host.define(linker).and_then([&] { return http.define(linker); }); !defined)
            // uncovered-begin(host-undefinable)
            co_return fail(Refusal::InternalError,
                           std::format("{}: error: internal error: the WASI host cannot be defined", input));
        // uncovered-end(host-undefinable)
        auto const guard =
            wasi::policy::KeyDirectoryGuard { context.environment.fileSystem, *keyDirectory->handle };
        auto const allocator = engine.defaultMemoryAllocator();
        auto const parts = StoreParts { .input = input,
                                        .engine = &engine,
                                        .allocator = allocator.get(),
                                        .config = &config,
                                        .component = &*component,
                                        .linker = &linker,
                                        .services = services,
                                        .grants = &*grants,
                                        .limits = &limits,
                                        .guard = &guard,
                                        .keyDirectory = &*keyDirectory };
        // One store before listening: a refused grant, an import this build lacks or instances that take more
        // than a request may (ServeLimit::MaxInstanceBytes) end the serve here.
        auto const instanceBytes = co_await instanceBytesOf(parts);
        if (!instanceBytes)
            co_return std::unexpected { instanceBytes.error() };
        use.instanceBytes = *instanceBytes;
        auto const bounds = boundsFor(use);
        if (!bounds)
            co_return fail(Refusal::CommandLine, std::format("{}: error: {}", input, bounds.error()));

        auto listener = core::net::listen(*loop, listenAddress->host, listenAddress->port);
        if (!listener)
            co_return fail(Refusal::ListenFailed,
                           std::format("isoline: error: cannot listen on {}: {}",
                                       arguments.value(VerbOption::Listen),
                                       listener.error().toString()));
        // The first line of the diagnostics, which a client waits for (D9).
        context.diagnostics << "isoline: serving " << urlOf(*listenAddress, (*listener)->boundPort()) << '\n'
                            << std::flush;

        context.diagnostics << std::format(
            "isoline: each request's store may take {} bytes; {} at once\n",
            bounds->perStoreBytes,
            std::min(bounds->maxConcurrent, ServeAdmission { *loop, *bounds }.slots()))
                            << std::flush;

        auto const spawnedBefore = loop->spawnedCount();
        auto const& clock = context.environment.deadlineClock != nullptr
                                ? *context.environment.deadlineClock
                                : core::platform::defaultSteadyClock();
        auto watchdog = RequestWatchdog { clock };
        auto admission = ServeAdmission { *loop, *bounds };
        auto stores =
            ServeStores { parts,
                          LeaseParts { .watchdog = &watchdog, .clock = &clock, .timeout = *requestTimeout },
                          admission };
        auto handler = wasi::http::ComponentHttpHandler {
            http, stores, wasi::http::ServiceOptions { .postResponseGrace = *grace }
        };
        auto serving = *lifecycle;
        serving.stores = &stores;
        auto const end = co_await serveUntilTerminated(
            loop, listener->get(), &handler, termination->get(), std::move(serving));
        // The stores still streaming a response hold flows on the loop, which end with their connections.
        auto const deadline = loop->clock().now() + PumpDrainDeadline;
        // One poll at least: whether a pump outlived its store is the loop's timing, which a test cannot fix.
        do
            co_await loop->delay(PumpDrainPoll);
        while (loop->spawnedCount() > spawnedBefore && loop->clock().now() < deadline);
        context.diagnostics << endWords(end) << '\n' << std::flush;
        auto outcome = std::expected<void, Failure> {};
        if (log)
            outcome = writeCallLog(context, *logPath, log->log());
        (*termination)->acknowledge();
        co_return outcome;
    }
} // namespace

core::async::Task<ExitCode> serveVerb(VerbContext context, VerbArguments arguments)
{
    auto subject = arguments.input;
    co_return reported(context, co_await guarded(serve(context, std::move(arguments)), std::move(subject)));
}

} // namespace isoline::cli
