// SPDX-License-Identifier: Apache-2.0
// isoline_threads_runner_standin <module> <agents> <seed> <deadline-ms>: speaks wasmtime-threads-runner's
// protocol (WasmtimeThreadsRunner.hpp) with Isoline's reference engine on real threads, so that the client,
// the protocol and the T2 comparison are tested in every build, the ones without the real runner too.
#include <core/platform/NativeFileSystem.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

#include <ProcessRunner.hpp>
#include <ThreadsObservation.hpp>
#include <ThreadsRunner.hpp>
#include <TrapMapping.hpp>
#include <WasmtimeThreadsRunner.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

namespace
{

[[nodiscard]] uint64_t numberOf(std::string_view word)
{
    auto value = uint64_t { 0 };
    std::from_chars(word.data(), word.data() + word.size(), value);
    return value;
}

/// The message Wasmtime gives a trap of @p code: the first TrapMappingRows row that agrees with it.
[[nodiscard]] std::string_view messageOf(isoline::runtime::TrapCode code)
{
    for (auto const& row: isoline::differential::TrapMappingRows)
        if (std::ranges::contains(row.agreeing(), code))
            return row.message;
    return "unmapped trap";
}

} // namespace

int main(int argc, char** argv)
{
    using namespace isoline::differential;
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    if (arguments.size() != 5)
    {
        std::println(stderr, "usage: isoline_threads_runner_standin <module> <agents> <seed> <deadline-ms>");
        return 2;
    }
    auto const module = core::platform::NativeFileSystem::instance().readFile(arguments[1]);
    if (!module)
    {
        std::println(stderr, "{}", module.error());
        return 2;
    }
    auto const bytes = std::as_bytes(std::span { *module });
    auto const program = ThreadsProgram { .text = {},
                                          .bytes = bytes,
                                          .agents = static_cast<uint32_t>(numberOf(arguments[2])) };
    auto const observation =
        observeThreads(threadsParticipants().front(),
                       program,
                       ThreadsRunConfig { .execution = ThreadsExecution::RealThreads,
                                          .mode = isoline::runtime::ExecutionMode::Production,
                                          .seed = numberOf(arguments[3]),
                                          .deadline = std::chrono::milliseconds { numberOf(arguments[4]) } });
    if (observation.failure == RunFailure::Deadline)
    {
        std::println(stderr, "past the deadline of {} ms", numberOf(arguments[4]));
        return ThreadsRunnerDeadlineExit;
    }
    if (observation.failure != RunFailure::None)
    {
        std::println(stderr, "the run failed: {}", static_cast<int>(observation.failure));
        return 1;
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, observation.agents.size()))
    {
        auto const& agent = observation.agents[index];
        if (agent.trap)
        {
            std::println("agent {} trap {}", index, messageOf(*agent.trap));
            continue;
        }
        std::print("agent {} ok", index);
        for (auto const result: agent.results)
            std::print(" {}", result);
        std::println();
    }
    std::println("memory {} {}", observation.memoryPages, observation.memoryDigest);
    return 0;
}
