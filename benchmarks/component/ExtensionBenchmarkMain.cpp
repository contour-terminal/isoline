// SPDX-License-Identifier: Apache-2.0
//
// isoline-component-benchmark: one run of the extension benchmark, as measure.py times it and counts its
// instructions (docs/design/component-model.md, "Measured against Contour's codec").
//
// Usage: isoline-component-benchmark <path> <engine> <phase> <iterations> <guest.wasm>
//        isoline-component-benchmark --list
//
// It prints the run's checksum, which every path's run of the same phase and iterations shares, and the calls
// it made; a failed run prints why and exits 1, a bad command line exits 2. --list prints the tables a run is
// named from, one row a line (`path <name>`, `phase <name> <iterations> <warmup>`, `engine <name>`), as
// measure.py reads them.

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "ExtensionBenchmark.hpp"

namespace
{

using isoline::benchmarks::component::CallPaths;
using isoline::benchmarks::component::Engines;
using isoline::benchmarks::component::ExtensionRunRequest;
using isoline::benchmarks::component::Phases;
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

/// The bytes of the file at @p path; none when it cannot be read.
[[nodiscard]] std::optional<std::vector<std::byte>> bytesOf(std::string const& path)
{
    auto stream = std::ifstream { path, std::ios::binary };
    if (!stream.is_open())
        return std::nullopt;
    auto const characters = std::vector<char> { std::istreambuf_iterator<char> { stream }, {} };
    auto bytes = std::vector<std::byte> {};
    bytes.reserve(characters.size());
    for (auto const character: characters)
        bytes.push_back(static_cast<std::byte>(character));
    return bytes;
}

/// Prints the tables a run is named from, in their order.
void list()
{
    for (auto const& row: CallPaths)
        std::fputs(std::format("path {}\n", row.name).c_str(), stdout);
    for (auto const& row: Phases)
        std::fputs(std::format("phase {} {} {}\n", row.name, row.iterations, row.warmup).c_str(), stdout);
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
    if (arguments.size() != 6)
    {
        std::fputs("usage: isoline-component-benchmark <path> <engine> <phase> <iterations> <guest.wasm>\n",
                   stderr);
        return ExitUsage;
    }
    auto const path = rowNamed(CallPaths, arguments[1]);
    auto const engine = rowNamed(Engines, arguments[2]);
    auto const phase = rowNamed(Phases, arguments[3]);
    auto const iterations = countOf(arguments[4]);
    auto const component = bytesOf(arguments[5]);
    if (!path || !engine || !phase || !iterations || !component)
    {
        std::fputs(
            "isoline-component-benchmark: an unknown path, engine or phase, a bad count, or no guest\n",
            stderr);
        return ExitUsage;
    }
    auto const result =
        isoline::benchmarks::component::runExtension(ExtensionRunRequest { .component = *component,
                                                                           .path = path->path,
                                                                           .engine = engine->engine,
                                                                           .phase = phase->phase,
                                                                           .iterations = *iterations });
    if (!result)
    {
        std::fputs(std::format("isoline-component-benchmark: {}\n", result.error().detail).c_str(), stderr);
        return ExitRunFailed;
    }
    std::fputs(std::format("checksum {:016x}\ncalls {}\n",
                           isoline::benchmarks::component::checksumOf(*result),
                           result->calls)
                   .c_str(),
               stdout);
    return 0;
}
