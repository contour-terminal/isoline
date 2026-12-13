// SPDX-License-Identifier: Apache-2.0
//
// isoline-component-async-benchmark: one run of the async call benchmark (P12 D20), as measure.py's
// `run --benchmark async` counts its instructions.
//
// Usage: isoline-component-async-benchmark <scenario> <engine> <iterations>
//        isoline-component-async-benchmark --list
//
// It prints the run's checksum, the sum of what its calls returned, which every scenario's run of the same
// iterations shares; a failed run prints why and exits 1, a bad command line exits 2. --list prints the
// tables a run is named from, one row a line (`scenario <name> <iterations> <warmup>`, `engine <name>`), as
// measure.py reads them.

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>

#include "AsyncCallBenchmark.hpp"
#include "ExtensionBenchmark.hpp"

namespace
{

using isoline::benchmarks::component::AsyncIterations;
using isoline::benchmarks::component::AsyncRunConfig;
using isoline::benchmarks::component::AsyncScenarios;
using isoline::benchmarks::component::AsyncWarmup;
using isoline::benchmarks::component::Engines;
using isoline::benchmarks::component::rowNamed;

/// The exit status of a run that failed, and of a command line that names no run.
constexpr int ExitRunFailed = 1;
constexpr int ExitUsage = 2;

/// @p text as an iteration count; none when it is not a decimal u32.
[[nodiscard]] std::optional<uint32_t> countOf(std::string_view text) noexcept
{
    auto count = uint32_t { 0 };
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), count);
    if (error != std::errc {} || end != text.data() + text.size())
        return std::nullopt;
    return count;
}

/// Prints the tables a run is named from, in their order.
void list()
{
    for (auto const& row: AsyncScenarios)
        std::fputs(std::format("scenario {} {} {}\n", row.name, AsyncIterations, AsyncWarmup).c_str(),
                   stdout);
    for (auto const& row: Engines)
        std::fputs(std::format("engine {}\n", row.name).c_str(), stdout);
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    if (arguments.size() == 2 && std::string_view { arguments[1] } == "--list")
    {
        list();
        return 0;
    }
    if (arguments.size() != 4)
    {
        std::fputs("usage: isoline-component-async-benchmark <scenario> <engine> <iterations>\n", stderr);
        return ExitUsage;
    }
    auto const scenario = rowNamed(AsyncScenarios, arguments[1]);
    auto const engine = rowNamed(Engines, arguments[2]);
    auto const iterations = countOf(arguments[3]);
    if (!scenario || !engine || !iterations)
    {
        std::fputs("isoline-component-async-benchmark: an unknown scenario or engine, or a bad count\n",
                   stderr);
        return ExitUsage;
    }
    auto const checksum = isoline::benchmarks::component::runAsyncScenario(
        scenario->scenario, engine->engine, *iterations, AsyncRunConfig {});
    if (!checksum)
    {
        std::fputs(std::format("isoline-component-async-benchmark: {}\n", checksum.error()).c_str(), stderr);
        return ExitRunFailed;
    }
    std::fputs(std::format("checksum {}\ncalls {}\n", *checksum, *iterations).c_str(), stdout);
    return 0;
}
