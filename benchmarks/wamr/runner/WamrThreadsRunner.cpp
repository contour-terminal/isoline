// SPDX-License-Identifier: Apache-2.0
//
// isoline-threads-wamr <module> <agents> <seed> <deadline-ms>
//
// WAMR's side of the threads benchmarks (P21 D13): runs a threads program's agents on WAMR's fast interpreter
// built with shared memories (the wamr-threads variant), each an exec env on a thread of its own. It speaks
// the protocol of wasmtime-threads-runner (tests/differential/WasmtimeThreadsRunner.hpp): by agent index
// `agent <index> ok <r0> .. <r4>` or `agent <index> trap <WAMR's message>`, then `memory <pages> <FNV-1a 64>`
// and `time <nanoseconds>`, the wall clock from releasing the first agent to the last one's return.
//
// WAMR shares a memory only between instances of one module spawned from one parent
// (wasm_runtime_spawn_exec_env), and only when the module carries an auxiliary stack: a mutable i32
// __stack_pointer global and the __data_end and __heap_base exports (Task 0). So the module defines its
// memory and those globals itself rather than importing env.mem; benchmark.py rewrites each kernel so
// (wamrThreadsText()). Every agent, a lone one included, runs in a spawned exec env, so that a single-agent
// row pays what a multi-agent row's agents pay. The seed and the deadline are accepted for the protocol's
// sake; the kernels end on their own.
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "wasm_export.h"

namespace
{

/// wasmtime-threads-runner's exit statuses, which the protocol's client reads.
enum class ThreadsRunnerExit : uint8_t
{
    Answered = 0, ///< Every agent ended; the answer is on standard output.
    Failed = 1,   ///< The module did not load or instantiate, or an agent could not be spawned.
    Usage = 2,    ///< The arguments are not the protocol's.
};

constexpr auto AgentExport = "agent";    ///< ThreadsAgentExport.
constexpr auto AgentResultCount = 5U;    ///< AgentResultCount: agent(index) returns five i64 digests.
constexpr auto StackBytes = 64U * 1024U; ///< Each exec env's operand stack.
constexpr auto MaximumAgents = 64U;      ///< WAMR's thread manager's limit, raised from its default of 4.
constexpr auto PageBytes = 64U * 1024U;  ///< A WebAssembly page.
constexpr auto FnvOffset = uint64_t { 14695981039346656037ULL };
constexpr auto FnvPrime = uint64_t { 1099511628211ULL };

[[nodiscard]] int exitWith(ThreadsRunnerExit status)
{
    return static_cast<int>(status);
}

[[nodiscard]] int fail(std::string_view what)
{
    std::println(stderr, "isoline-threads-wamr: {}", what);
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

[[nodiscard]] std::optional<std::vector<uint8_t>> readFile(char const* path)
{
    auto file = std::ifstream { path, std::ios::binary };
    if (!file)
        return std::nullopt;
    return std::vector<uint8_t> { std::istreambuf_iterator<char> { file },
                                  std::istreambuf_iterator<char> {} };
}

/// The FNV-1a 64 of @p bytes: ThreadsObservation's digestOf().
[[nodiscard]] uint64_t digestOf(std::span<uint8_t const> bytes)
{
    auto digest = FnvOffset;
    for (auto const byte: bytes)
        digest = (digest ^ byte) * FnvPrime;
    return digest;
}

/// One agent: its exec env, and how its call ended.
struct Agent
{
    wasm_exec_env_t env = nullptr;
    std::array<uint64_t, AgentResultCount> results {};
    std::optional<std::string> trap; ///< WAMR's message, where its call trapped.
};

void runAgent(Agent& agent, uint32_t index, std::atomic<bool> const& released)
{
    wasm_runtime_init_thread_env();
    auto* const instance = wasm_runtime_get_module_inst(agent.env);
    auto* const function = wasm_runtime_lookup_function(instance, AgentExport);
    auto results = std::array<wasm_val_t, AgentResultCount> {};
    auto argument = wasm_val_t {};
    argument.kind = WASM_I32;
    argument.of.i32 = static_cast<int32_t>(index);
    while (!released.load(std::memory_order_acquire))
        std::this_thread::yield();
    if (function == nullptr
        || !wasm_runtime_call_wasm_a(agent.env, function, AgentResultCount, results.data(), 1, &argument))
    {
        auto const* const message = wasm_runtime_get_exception(instance);
        agent.trap = std::string { message != nullptr ? message : "no agent export" };
    }
    else
    {
        for (auto const slot: std::views::iota(0U, AgentResultCount))
            agent.results[slot] = static_cast<uint64_t>(results[slot].of.i64);
    }
    wasm_runtime_destroy_thread_env();
}

} // namespace

int main(int argc, char** argv)
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    auto const agentCount = arguments.size() == 5 ? numberOf(arguments[2]) : std::nullopt;
    if (!agentCount || *agentCount == 0 || *agentCount > MaximumAgents || !numberOf(arguments[3])
        || !numberOf(arguments[4]))
    {
        std::println(stderr, "usage: isoline-threads-wamr <module> <agents> <seed> <deadline-ms>");
        return exitWith(ThreadsRunnerExit::Usage);
    }
    auto bytes = readFile(arguments[1]);
    if (!bytes)
        return fail(std::format("cannot read {}", arguments[1]));

    if (!wasm_runtime_init())
        return fail("wasm_runtime_init failed");
    wasm_runtime_set_max_thread_num(MaximumAgents);
    auto error = std::array<char, 256> {};
    auto* const module =
        wasm_runtime_load(bytes->data(), static_cast<uint32_t>(bytes->size()), error.data(), error.size());
    if (module == nullptr)
        return fail(std::format("the module did not load: {}", error.data()));
    auto* const parent = wasm_runtime_instantiate(module, StackBytes, 0, error.data(), error.size());
    if (parent == nullptr)
        return fail(std::format("the module did not instantiate: {}", error.data()));
    auto* const main = wasm_runtime_create_exec_env(parent, StackBytes);

    auto agents = std::vector<Agent>(*agentCount);
    for (auto& agent: agents)
    {
        agent.env = wasm_runtime_spawn_exec_env(main);
        if (agent.env == nullptr)
            return fail("an agent's exec env could not be spawned");
    }
    auto released = std::atomic<bool> { false };
    auto threads = std::vector<std::thread> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, agents.size()))
        threads.emplace_back(
            runAgent, std::ref(agents[index]), static_cast<uint32_t>(index), std::cref(released));
    auto const start = std::chrono::steady_clock::now();
    released.store(true, std::memory_order_release);
    for (auto& thread: threads)
        thread.join();
    auto const wallClock = std::chrono::nanoseconds { std::chrono::steady_clock::now() - start };

    for (auto const index: std::views::iota(std::size_t { 0 }, agents.size()))
    {
        auto const& agent = agents[index];
        if (agent.trap)
        {
            std::println("agent {} trap {}", index, *agent.trap);
            continue;
        }
        std::print("agent {} ok", index);
        for (auto const result: agent.results)
            std::print(" {}", result);
        std::println();
    }
    auto* const memory = wasm_runtime_get_default_memory(parent);
    auto const pages = wasm_memory_get_cur_page_count(memory);
    auto const contents = std::span { static_cast<uint8_t const*>(wasm_memory_get_base_address(memory)),
                                      static_cast<std::size_t>(pages) * PageBytes };
    std::println("memory {} {}", pages, digestOf(contents));
    std::println("time {}", wallClock.count());

    for (auto& agent: agents)
        wasm_runtime_destroy_spawned_exec_env(agent.env);
    wasm_runtime_destroy_exec_env(main);
    wasm_runtime_deinstantiate(parent);
    wasm_runtime_unload(module);
    wasm_runtime_destroy();
    return exitWith(ThreadsRunnerExit::Answered);
}
