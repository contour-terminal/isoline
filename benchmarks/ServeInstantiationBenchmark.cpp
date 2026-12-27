// SPDX-License-Identifier: Apache-2.0
// The per-request cost of `isoline serve` (P14b D9, Task 16): what every request pays before its handler
// runs, because each request gets a fresh store. P8's cache removes compilation only: there is no pooling and
// no copy-on-write, so every request still opens its WASI context (its preopens reopened), maps the store's
// memories, copies the data segments and runs the start functions. This measures exactly what serve's
// makeStore() does, under serve's own limits (applyServeLimits()), on a component loaded once:
//
// - context: wasi::WasiContext::create() of the grants (the preopens opened, the seed drawn);
// - instantiate: a ComponentStore over that context and ComponentStore::instantiate() of the component;
// - destroy: the store's destruction, which serve pays after the response;
// - request: the three together, a request's store from start to end.
//
// Each phase's median microseconds per store over five timed runs, after a warm-up run, print as
// `serve-instantiation <engine> <phase> <microseconds>`; the numbers are taken on a quiet machine
// (docs/performance.md, "isoline serve: a store per request").
//
// Usage: isoline-benchmark-serve-instantiation --component <path> [--iterations <stores per run>]
//                                              [--engine compiled|interpreter] [--dir <host directory>]
// (default 1 000 stores per run, the compiled engine, no preopen; --dir grants one
// read-only preopen, as `--dir` does). The component is the wasi-testsuite's http-service.wasm
// (prebuilt/http-service.wasm of target wasi-testsuite-fetch). Exit status 77 where the component is missing.
#include <core/Utils.hpp>
#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <core/net/PlatformLoop.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <GuestRun.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/cli/ComponentSupport.hpp>
#include <isoline/cli/ServeBounds.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/wasi/Grants.hpp>
#include <isoline/wasi/NativeWasiServices.hpp>
#include <isoline/wasi/StoreThread.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/http/ComponentNetwork.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>

namespace
{

namespace componentApi = isoline::component::api;
using Clock = std::chrono::steady_clock;

/// The timed runs, of which the median is reported.
constexpr auto TimedRuns = std::size_t { 5 };

/// The stores of one run, unless --iterations says otherwise.
constexpr auto DefaultIterations = uint64_t { 1'000 };

/// The threads the WASI services' blocking calls run on (as serve's).
constexpr auto WasiBlockingThreads = std::size_t { 2 };

/// The exit status of a run without its component.
constexpr auto SkipStatus = 77;

/// The exit status of a refused command line or a failed measurement.
constexpr auto FailureStatus = 1;

/// One engine --engine names.
struct EngineRow
{
    std::string_view name;                ///< Its name on the command line and in the report.
    isoline::api::ExecutionEngine engine; ///< The engine.
};

/// The engines it measures.
constexpr auto EngineRows = std::to_array<EngineRow>({
    { .name = "compiled", .engine = isoline::api::ExecutionEngine::Compiled },
    { .name = "interpreter", .engine = isoline::api::ExecutionEngine::Interpreter },
});

/// The phases of a request's store, in the order they are reported.
enum class Phase : uint8_t
{
    Context,
    Instantiate,
    Destroy,
    Request,
};

/// The phases' names in the report, indexed by Phase.
constexpr auto PhaseNames =
    std::to_array<std::string_view>({ "context", "instantiate", "destroy", "request" });

/// The total time of each phase over one run's stores, indexed by Phase.
using PhaseTimes = std::array<Clock::duration, PhaseNames.size()>;

/// The command line.
struct Arguments
{
    std::filesystem::path component;              ///< The service component.
    uint64_t iterations = DefaultIterations;      ///< The stores of one run.
    EngineRow engine = EngineRows[0];             ///< The engine.
    std::optional<std::filesystem::path> preopen; ///< The one read-only preopen; none by default.
};

/// The command line @p arguments, without the program's name.
/// @return It; or why it is refused.
[[nodiscard]] std::expected<Arguments, std::string> parseArguments(std::span<char const* const> arguments)
{
    auto parsed = Arguments {};
    auto haveComponent = false;
    if (arguments.size() % 2 != 0)
        return std::unexpected { std::format("{}: needs a value", arguments.back()) };
    for (auto const pair: std::views::iota(std::size_t { 0 }, arguments.size() / 2))
    {
        auto const name = std::string_view { arguments[2 * pair] };
        auto const value = std::string_view { arguments[(2 * pair) + 1] };
        if (name == "--component")
        {
            parsed.component = value;
            haveComponent = true;
        }
        else if (name == "--iterations")
        {
            auto const [end, error] =
                std::from_chars(value.data(), value.data() + value.size(), parsed.iterations);
            if (error != std::errc {} || end != value.data() + value.size() || parsed.iterations == 0)
                return std::unexpected { std::format("--iterations {}: not a positive count", value) };
        }
        else if (name == "--engine")
        {
            auto const row = std::ranges::find(EngineRows, value, &EngineRow::name);
            if (row == EngineRows.end())
                return std::unexpected { std::format("--engine {}: compiled or interpreter", value) };
            parsed.engine = *row;
        }
        else if (name == "--dir")
            parsed.preopen = std::filesystem::path { value };
        else
            return std::unexpected { std::format("{}: unknown option", name) };
    }
    if (!haveComponent)
        return std::unexpected { std::string { "--component is required" } };
    return parsed;
}

/// What every store of the measurement is made of, as serve's StoreParts; borrowed.
struct StoreParts
{
    isoline::api::Engine const* engine;          ///< The component's engine.
    isoline::api::IMemoryAllocator* allocator;   ///< Its memories' allocator.
    componentApi::ComponentConfig const* config; ///< Its features and serve's caps.
    componentApi::Component const* component;    ///< The component.
    componentApi::Linker const* linker;          ///< WASI and wasi:http, defined.
    isoline::wasi::WasiServices services;        ///< Every store's services.
    isoline::wasi::Grants const* grants;         ///< Every store's grants.
    isoline::wasi::WasiLimits const* limits;     ///< Their caps.
};

/// Makes, and destroys, @p count stores as serve's makeStore() makes one per request, adding each phase's
/// time to @p times.
/// @return Nothing; or why a store could not be made.
[[nodiscard]] core::async::Task<std::expected<void, std::string>> runStores(StoreParts parts,
                                                                            uint64_t count,
                                                                            PhaseTimes* times)
{
    for ([[maybe_unused]] auto const store: std::views::iota(uint64_t { 0 }, count))
    {
        auto const start = Clock::now();
        auto context = co_await isoline::wasi::WasiContext::create(
            parts.services, *parts.grants, *parts.limits, nullptr);
        if (!context)
            co_return std::unexpected { std::string { "the WASI context could not be made" } };
        auto const contextMade = Clock::now();
        auto made = std::make_unique<componentApi::ComponentStore>(
            *parts.engine, *parts.allocator, *parts.config, std::move(*context));
        auto instantiated = Clock::time_point {};
        {
            // The instance goes before its store, as RequestStore's members do.
            auto const instance = made->instantiate(*parts.component, *parts.linker);
            if (!instance)
                co_return std::unexpected { std::string { "the component could not be instantiated" } };
            instantiated = Clock::now();
        }
        made.reset();
        auto const destroyed = Clock::now();
        (*times)[static_cast<std::size_t>(Phase::Context)] += contextMade - start;
        (*times)[static_cast<std::size_t>(Phase::Instantiate)] += instantiated - contextMade;
        (*times)[static_cast<std::size_t>(Phase::Destroy)] += destroyed - instantiated;
        (*times)[static_cast<std::size_t>(Phase::Request)] += destroyed - start;
    }
    co_return std::expected<void, std::string> {};
}

/// The bytes of @p path.
/// @return Them; or none where it cannot be read.
[[nodiscard]] std::optional<std::vector<std::byte>> readFile(std::filesystem::path const& path)
{
    auto const text = core::platform::NativeFileSystem::instance().readFile(path);
    if (!text)
        return std::nullopt;
    auto const bytes = std::as_bytes(std::span { *text });
    return std::vector<std::byte>(bytes.begin(), bytes.end());
}

/// Prints @p text as the run's error. @return FailureStatus.
int failed(std::string_view text)
{
    std::println(stderr, "isoline-benchmark-serve-instantiation: error: {}", text);
    return FailureStatus;
}

/// Measures the stores @p arguments asks for.
/// @return The exit status.
[[nodiscard]] int measure(Arguments const& arguments)
{
    if (!std::filesystem::exists(arguments.component))
    {
        std::println(
            stderr,
            "isoline-benchmark-serve-instantiation: skipped: {} is missing (target wasi-testsuite-fetch)",
            arguments.component.string());
        return SkipStatus;
    }
    auto const bytes = readFile(arguments.component);
    if (!bytes)
        return failed(std::format("cannot read {}", arguments.component.string()));

    // serve's engine and limits (ServeVerb.cpp): the caps of every request's store.
    auto engineConfig = isoline::benchmarks::configuredForEngine(
        isoline::api::EngineConfig { .engine = arguments.engine.engine },
        isoline::api::HostCpuFeatureProbe {}.features());
    auto componentLimits = isoline::component::ComponentLimits {};
    isoline::cli::applyServeLimits(componentLimits, engineConfig);
    auto const engine = isoline::api::Engine { engineConfig };
    auto const config = componentApi::ComponentConfig { .features = isoline::cli::componentFeaturesFor(
                                                            isoline::cli::ComponentHosting::Service),
                                                        .limits = componentLimits };
    auto loader = componentApi::EngineCoreModuleLoader { engine };
    auto validator = componentApi::EngineCoreModuleValidator { engine };
    auto const component = componentApi::Component::load(engine, *bytes, config, loader, validator);
    if (!component)
        return failed(std::format("{} could not be loaded", arguments.component.string()));

    auto loop = core::net::PlatformLoop {};
    isoline::wasi::requireStoreOnLoopThread(loop);
    auto const thread = engine.prepareThread();
    if (!thread)
        return failed("the thread could not be prepared");
    auto blocking = core::async::ThreadPoolExecutor { WasiBlockingThreads };
    auto nativeServices = isoline::wasi::makeNativeWasiServices(loop, blocking);
    if (!nativeServices)
        return failed("the WASI services could not be made");
    auto closedInput = isoline::cli::ClosedStandardInput {};
    // serve's services: the native ones, standard input at its end (serviceServices() in ServeVerb.cpp).
    auto const native = (*nativeServices)->services();
    auto const services = isoline::wasi::WasiServices { .loop = native.loop,
                                                        .blocking = native.blocking,
                                                        .fileSystem = native.fileSystem,
                                                        .pathPolicy = native.pathPolicy,
                                                        .random = native.random,
                                                        .insecureRandom = native.insecureRandom,
                                                        .wallClock = native.wallClock,
                                                        .standardInput = closedInput,
                                                        .standardOutput = native.standardOutput,
                                                        .standardError = native.standardError,
                                                        .resolver = native.resolver,
                                                        .sockets = native.sockets,
                                                        .terminals = native.terminals,
                                                        .recorder = nullptr };
    auto const limits = isoline::wasi::WasiLimits {};
    auto network = isoline::wasi::http::ComponentNetwork {
        loop, services.resolver, isoline::wasi::policy::NetworkPolicy::denyAll(), nullptr
    };
    auto const host = isoline::wasi::WasiHost { services, limits };
    auto const http = isoline::wasi::http::WasiHttp { host, network.services() };
    auto linker = componentApi::Linker { config };
    if (!host.define(linker).and_then([&] { return http.define(linker); }))
        return failed("the WASI host could not be defined");
    auto grants = isoline::wasi::Grants { .arguments = { arguments.component.filename().string() },
                                          .environment = {},
                                          .directories = {},
                                          .initialWorkingDirectory = std::nullopt };
    if (arguments.preopen)
        grants.directories.push_back(
            isoline::wasi::DirectoryGrant { .hostDirectory = *arguments.preopen, .guestPath = "/" });
    auto const allocator = engine.defaultMemoryAllocator();
    auto const parts = StoreParts { .engine = &engine,
                                    .allocator = allocator.get(),
                                    .config = &config,
                                    .component = &*component,
                                    .linker = &linker,
                                    .services = services,
                                    .grants = &grants,
                                    .limits = &limits };

    auto warmUp = PhaseTimes {};
    if (auto const ran = loop.blockOn(runStores(parts, arguments.iterations, &warmUp)); !ran)
        return failed(ran.error());
    auto runs = std::vector<PhaseTimes>(TimedRuns);
    for (auto& run: runs)
        if (auto const ran = loop.blockOn(runStores(parts, arguments.iterations, &run)); !ran)
            return failed(ran.error());
    for (auto const [index, name]: core::views::enumerate(PhaseNames))
    {
        auto perStore = std::vector<double> {};
        for (auto const& run: runs)
            perStore.push_back(std::chrono::duration<double, std::micro> { run[index] }.count()
                               / static_cast<double>(arguments.iterations));
        std::ranges::sort(perStore);
        std::println(
            "serve-instantiation {} {} {:.1f}", arguments.engine.name, name, perStore[perStore.size() / 2]);
    }
    return 0;
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const parsed = parseArguments(std::span { argv, static_cast<std::size_t>(argc) }.subspan(1));
    if (!parsed)
        return failed(parsed.error());
    return measure(*parsed);
}
