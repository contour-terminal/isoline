// SPDX-License-Identifier: Apache-2.0
//
// isoline-threads-runner <module> <agents> <seed> <deadline-ms> [participant]
//
// Isoline's side of the threads benchmarks (P21 D13, D14): runs a threads program's agents on the fast
// interpreter, each a store on a thread of its own, in Production mode, every one importing one shared
// memory, through the threads lanes' own harness (observeThreads(), ThreadsExecution::RealThreads). It speaks
// the protocol of wasmtime-threads-runner (tests/differential/WasmtimeThreadsRunner.hpp), so that
// benchmark.py drives every column alike: by agent index `agent <index> ok <r0> .. <r4>` or `agent <index>
// trap <message>`, then `memory <pages> <FNV-1a 64>` and `time <nanoseconds>`. The time is the whole run's:
// the load, the instantiation of every agent and the agents themselves, which on the kernels' millions of
// iterations is the agents' time to well below their noise, and errs against Isoline where it is not.
//
// [participant] names one of threadsParticipants() ("interpreter.tailcall", "reference", ...); by default the
// interpreter under the build's best dispatch, the one the bar measures.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <ThreadsRunner.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/runtime/Trap.hpp>

namespace
{

using namespace isoline;
using namespace isoline::differential;

/// How the runner exits: wasmtime-threads-runner's statuses, which the protocol's client reads.
enum class ThreadsRunnerExit : uint8_t
{
    Answered = 0, ///< Every agent ended; the answer is on standard output.
    Failed = 1,   ///< The module did not load or instantiate, or the harness failed.
    Usage = 2,    ///< The arguments are not the protocol's.
    Deadline = 3, ///< The agents ran past the deadline and were interrupted: no answer.
};

[[nodiscard]] int exitWith(ThreadsRunnerExit status)
{
    return static_cast<int>(std::to_underlying(status));
}

[[nodiscard]] int fail(std::string_view what)
{
    std::println(stderr, "isoline-threads-runner: {}", what);
    return exitWith(ThreadsRunnerExit::Failed);
}

[[nodiscard]] std::optional<uint64_t> numberOf(std::string_view text)
{
    auto value = uint64_t { 0 };
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc {} || end != text.data() + text.size())
        return std::nullopt;
    return value;
}

[[nodiscard]] std::optional<std::vector<std::byte>> readFile(char const* path)
{
    // Sized from the stream, then read in one go, as BenchmarkRunner reads: GCC 14 reports a potential null
    // dereference of the stream buffer inside an istreambuf_iterator slurp.
    auto file = std::ifstream { path, std::ios::binary | std::ios::ate };
    if (!file)
        return std::nullopt;
    auto const size = static_cast<std::streamoff>(file.tellg());
    if (size < 0)
        return std::nullopt;
    auto bytes = std::vector<std::byte>(static_cast<std::size_t>(size));
    if (!file.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
        return std::nullopt;
    return bytes;
}

/// The participant named @p name, or the interpreter under the build's best dispatch where none is named.
[[nodiscard]] std::optional<ThreadsParticipant> participantNamed(std::optional<std::string_view> name)
{
    auto const participants = threadsParticipants();
    auto const found = std::ranges::find_if(participants, [name](ThreadsParticipant const& participant) {
        if (name)
            return participant.name == *name;
        return participant.engine == runtime::ExecutionEngine::Interpreter
               && participant.dispatch == api::bestDispatch();
    });
    if (found == participants.end())
        return std::nullopt;
    return *found;
}

} // namespace

int main(int argc, char** argv)
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    auto const protocolArguments = arguments.size() == 5 || arguments.size() == 6;
    auto const agentCount = protocolArguments ? numberOf(arguments[2]) : std::nullopt;
    auto const seed = protocolArguments ? numberOf(arguments[3]) : std::nullopt;
    auto const deadline = protocolArguments ? numberOf(arguments[4]) : std::nullopt;
    if (!agentCount || *agentCount == 0 || !seed || !deadline)
    {
        std::println(stderr,
                     "usage: isoline-threads-runner <module> <agents> <seed> <deadline-ms> [participant]");
        return exitWith(ThreadsRunnerExit::Usage);
    }
    auto const participant = participantNamed(
        arguments.size() == 6 ? std::optional { std::string_view { arguments[5] } } : std::nullopt);
    if (!participant)
        return fail(std::format("no participant is named {}", arguments.size() == 6 ? arguments[5] : "best"));
    auto const bytes = readFile(arguments[1]);
    if (!bytes)
        return fail(std::format("cannot read {}", arguments[1]));

    auto const program =
        ThreadsProgram { .text = {}, .bytes = *bytes, .agents = static_cast<uint32_t>(*agentCount) };
    auto const config = ThreadsRunConfig { .execution = ThreadsExecution::RealThreads,
                                           .mode = runtime::ExecutionMode::Production,
                                           .seed = *seed,
                                           .deadline = std::chrono::milliseconds { *deadline } };
    auto const start = std::chrono::steady_clock::now();
    auto const observation = observeThreads(*participant, program, config);
    auto const wallClock = std::chrono::nanoseconds { std::chrono::steady_clock::now() - start };

    switch (observation.failure)
    {
        case RunFailure::None: break;
        case RunFailure::Deadline:
            std::println(stderr, "isoline-threads-runner: past the deadline of {} ms", *deadline);
            return exitWith(ThreadsRunnerExit::Deadline);
        case RunFailure::Deadlock: return fail("every agent left waited with no deadline");
        case RunFailure::Harness: return fail("the module did not load, or an agent could not be set up");
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, observation.agents.size()))
    {
        auto const& agent = observation.agents[index];
        if (agent.trap)
        {
            std::println("agent {} trap {}", index, runtime::specMessage(*agent.trap));
            continue;
        }
        std::print("agent {} ok", index);
        for (auto const result: agent.results)
            std::print(" {}", result);
        std::println();
    }
    std::println("memory {} {}", observation.memoryPages, observation.memoryDigest);
    std::println("time {}", wallClock.count());
    return exitWith(ThreadsRunnerExit::Answered);
}
