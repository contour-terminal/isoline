// SPDX-License-Identifier: Apache-2.0
//
// isoline-benchmark <module.wasm> <iterations> [--engine interpreter|reference|compiled]
//                   [--dispatch switch|threaded|tailcall] [--invocations <count>]
//                   [--bounds explicit|guard-parity|guard-capped] [--debug]
// isoline-benchmark --measure first-fault [--engine ...] [--bounds ...]
//
// Loads a benchmark guest (benchmarks/guests) on one Isoline engine (the compiled one given the running CPU's
// features, as an embedder that runs its code where it compiles it names them), calls its run(iterations)
// <count> times (once by default) and prints one JSON object to stdout: the engine, the checksum run()
// returned, and the load and invocation times by the steady clock. scripts/benchmark.py times the whole
// process with its own clock, which is what the benchmark reports; the inner times are for the cold-start
// row's breakdown and for the host→guest call round trip (iterations 0, many invocations). The composition
// root: the only place here that reads the clock, the file system and the CPU's features, and that installs
// the process's fault handler (--bounds guard-*: the compiled engine leaves its bounds checks to guard pages
// of a published layout, GuestRun.hpp's BoundsTable). --measure first-fault runs outOfBoundsModule() instead
// of a guest, once: the call's time from entry to its out-of-bounds trap returned, the process's first fault,
// which scripts/benchmark.py publishes as a cold row. --debug runs the interpreter's debug code with a
// debugger attached, whose one breakpoint is in a function that never runs (runGuest()).
#include <core/Clock.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <format>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "GuestRun.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineUse.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/VirtualMemory.hpp>

namespace
{

/// How the process ends: as scripts/benchmark.py reads it.
enum class ExitStatus : uint8_t
{
    Success = 0,   ///< The guest ran; the JSON object is on stdout.
    RunFailed = 1, ///< The guest could not be read, loaded or run.
    Usage = 2,     ///< The command line is wrong.
};

/// What a process measures.
enum class Measure : uint8_t
{
    Guest,      ///< A guest's run(iterations), invocations times.
    FirstFault, ///< One out-of-bounds access: the process's first fault.
};

/// What the command line asks for.
struct Arguments
{
    std::string module;       ///< The guest's path.
    uint32_t iterations = 0;  ///< run()'s argument.
    uint32_t invocations = 1; ///< How often run() is called.
    /// The engine, constructed with every feature a guest uses.
    isoline::api::EngineConfig config = [] {
        auto config = isoline::api::EngineConfig {};
        config.features = isoline::benchmarks::BenchmarkFeatures;
        return config;
    }();
    std::string_view engineName = "interpreter"; ///< The engine, as named.
    std::string_view dispatchName = "best";      ///< The dispatch, as named.
    isoline::benchmarks::BoundsRow const* bounds =
        isoline::benchmarks::BoundsTable.data(); ///< The bounds checks.
    Measure measure = Measure::Guest;            ///< What is measured.
};

/// The usage line.
constexpr auto Usage =
    std::string_view { "usage: isoline-benchmark <module.wasm> <iterations> [--engine "
                       "interpreter|reference|compiled] [--dispatch switch|threaded|tailcall] [--invocations "
                       "<count>] [--bounds explicit|guard-parity|guard-capped] [--debug]\n"
                       "       isoline-benchmark --measure first-fault [--engine ...] [--bounds ...]\n" };

/// @p text as a whole unsigned 32-bit number, or nothing.
std::optional<uint32_t> numberOf(std::string_view text)
{
    auto value = uint32_t { 0 };
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc {} || end != text.data() + text.size())
        return std::nullopt;
    return value;
}

/// The arguments of @p argv, or the message that refuses them.
std::expected<Arguments, std::string> parse(std::span<char const* const> argv)
{
    auto arguments = Arguments {};
    auto positional = std::vector<std::string_view> {};
    auto rest = argv.subspan(1);
    while (!rest.empty())
    {
        auto const word = std::string_view { rest.front() };
        rest = rest.subspan(1);
        if (!word.starts_with("--"))
        {
            positional.push_back(word);
            continue;
        }
        if (word == "--debug")
        {
            arguments.config.debugCode = isoline::api::DebugCode::Emitted;
            continue;
        }
        if (rest.empty())
            return std::unexpected { std::format("{} needs a value", word) };
        auto const value = std::string_view { rest.front() };
        rest = rest.subspan(1);
        if (word == "--engine")
        {
            auto const* const row = isoline::api::engines::rowNamed(value);
            if (row == nullptr)
                return std::unexpected { std::format("unknown engine '{}'", value) };
            arguments.config.engine = row->engine;
            arguments.engineName = row->name;
        }
        else if (word == "--dispatch")
        {
            auto const dispatch = isoline::interpreter::dispatchNamed(value);
            if (!dispatch)
                return std::unexpected { std::format("unknown dispatch '{}'", value) };
            if (!isoline::interpreter::isAvailable(*dispatch))
                return std::unexpected { std::format("this build did not compile the {} dispatch", value) };
            arguments.config.dispatch = *dispatch;
            arguments.dispatchName = value;
        }
        else if (word == "--invocations")
        {
            auto const count = numberOf(value);
            if (!count || *count == 0)
                return std::unexpected { std::format("--invocations takes a positive number, not '{}'",
                                                     value) };
            arguments.invocations = *count;
        }
        else if (word == "--bounds")
        {
            arguments.bounds = isoline::benchmarks::boundsNamed(value);
            if (arguments.bounds == nullptr)
                return std::unexpected { std::format("unknown bounds '{}'", value) };
        }
        else if (word == "--measure")
        {
            if (value == "first-fault")
                arguments.measure = Measure::FirstFault;
            else if (value != "guest")
                return std::unexpected { std::format("unknown measure '{}'", value) };
        }
        else
            return std::unexpected { std::format("unknown option {}", word) };
    }
    if (arguments.bounds->checks == isoline::benchmarks::BoundsChecks::GuardPages
        && arguments.config.engine != isoline::api::ExecutionEngine::Compiled)
        return std::unexpected { std::string { "guard pages are the compiled engine's alone" } };
    if (!isoline::api::engines::admitsDebugCode(arguments.config.engine, arguments.config.debugCode))
        return std::unexpected { std::string { "debug code is the interpreter's alone" } };
    if (arguments.measure == Measure::FirstFault)
    {
        if (!positional.empty())
            return std::unexpected { std::string { "--measure first-fault runs its own module" } };
        return arguments;
    }
    if (positional.size() != 2)
        return std::unexpected { std::string { "expected a module and an iteration count" } };
    arguments.module = std::string { positional[0] };
    auto const iterations = numberOf(positional[1]);
    if (!iterations || *iterations > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()))
        return std::unexpected { std::format("the iteration count '{}' is no number from 0 to 2^31-1",
                                             positional[1]) };
    arguments.iterations = *iterations;
    return arguments;
}

/// The bytes of the file at @p path, or nothing when it cannot be read.
std::optional<std::vector<std::byte>> readFile(std::string const& path)
{
    auto const text = core::platform::NativeFileSystem::instance().readFile(path);
    if (!text)
        return std::nullopt;
    auto const bytes = std::as_bytes(std::span { *text });
    return std::vector<std::byte> { bytes.begin(), bytes.end() };
}

/// @p duration in whole nanoseconds.
int64_t nanoseconds(core::SteadyDuration duration)
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
}

/// @p text as a JSON string literal: the guests' paths are the only strings, so quotes and backslashes are
/// what needs escaping, and control characters.
std::string jsonString(std::string_view text)
{
    auto quoted = std::string { "\"" };
    for (auto const c: text)
    {
        if (c == '"' || c == '\\')
            quoted += std::format("\\{}", c);
        else if (static_cast<unsigned char>(c) < 0x20)
            quoted += std::format("\\u{:04x}", static_cast<unsigned>(c));
        else
            quoted += c;
    }
    return quoted + "\"";
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = parse(std::span { argv, static_cast<std::size_t>(argc) });
    if (!arguments)
    {
        std::cerr << "isoline-benchmark: " << arguments.error() << '\n' << Usage;
        return static_cast<int>(ExitStatus::Usage);
    }
    auto const firstFault = arguments->measure == Measure::FirstFault;
    auto const bytes = firstFault ? std::optional<std::vector<std::byte>> {} : readFile(arguments->module);
    if (!firstFault && !bytes)
    {
        std::cerr << "isoline-benchmark: cannot read " << arguments->module << '\n';
        return static_cast<int>(ExitStatus::RunFailed);
    }
    auto faultHandler = std::shared_ptr<isoline::execution::FaultHandler> {};
    if (arguments->bounds->checks == isoline::benchmarks::BoundsChecks::GuardPages)
    {
        auto installed = isoline::execution::FaultHandler::install(
            isoline::execution::FaultHandlerConfig {}, isoline::platform::systemFaultInterception());
        if (!installed)
        {
            std::cerr << std::format("isoline-benchmark: the fault handler did not install (error {})\n",
                                     std::to_underlying(installed.error()));
            return static_cast<int>(ExitStatus::RunFailed);
        }
        faultHandler = std::move(*installed);
    }
    auto const clock = core::SteadyClock {};
    auto const config = isoline::benchmarks::withBounds(
        isoline::benchmarks::configuredForEngine(arguments->config,
                                                 isoline::api::HostCpuFeatureProbe {}.features()),
        *arguments->bounds,
        std::move(faultHandler),
        isoline::platform::SystemVirtualMemory {}.pageSize());
    auto const module =
        firstFault ? isoline::benchmarks::outOfBoundsModule() : std::span<std::byte const> { *bytes };
    auto const moduleName = firstFault ? std::string { "first-fault" } : arguments->module;
    auto const outcome = isoline::benchmarks::runGuest(
        config,
        isoline::benchmarks::GuestRunRequest {
            .module = module,
            .iterations = arguments->iterations,
            .invocations = arguments->invocations,
            .outcome = firstFault ? isoline::benchmarks::RunOutcome::TrapsOutOfBounds
                                  : isoline::benchmarks::RunOutcome::Returns,
        },
        clock);
    if (!outcome)
    {
        std::cerr << std::format("isoline-benchmark: {}: {} failed: {}\n",
                                 moduleName,
                                 isoline::benchmarks::nameOf(outcome.error().error),
                                 outcome.error().detail);
        return static_cast<int>(ExitStatus::RunFailed);
    }
    std::cout << std::format("{{\"runner\": \"isoline\", \"engine\": {}, \"dispatch\": {}, \"bounds\": {}, "
                             "\"module\": {}, \"iterations\": {}, \"invocations\": {}, \"checksum\": {}, "
                             "\"load_ns\": {}, \"invoke_ns\": {}}}\n",
                             jsonString(arguments->engineName),
                             jsonString(arguments->dispatchName),
                             jsonString(arguments->bounds->name),
                             jsonString(moduleName),
                             arguments->iterations,
                             arguments->invocations,
                             outcome->checksum,
                             nanoseconds(outcome->load),
                             nanoseconds(outcome->invoke));
    return static_cast<int>(ExitStatus::Success);
}
