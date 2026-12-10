// SPDX-License-Identifier: Apache-2.0
//
// wasmtime-threads-runner <module> <agents> <seed> <deadline-ms> [<setting>=<value> ...]
//
// Wasmtime's side of lane T2 and of the threads benchmarks (P21 D14): runs a threads program's agents on the
// pinned prebuilt Wasmtime C API (scripts/tools.lock's wasmtime-c-api), each a wasmtime_store_t on a thread
// of its own, every one importing one wasmtime_sharedmemory_t. The protocol is the client's,
// tests/differential/WasmtimeThreadsRunner.hpp; it prints, by agent index, `agent <index> ok <r0> .. <r4>` or
// `agent <index> trap <Wasmtime's message>`, then `memory <pages> <FNV-1a 64>` and `time <nanoseconds>`, the
// wall clock from releasing the first agent to the last one's return. Exit statuses: ThreadsRunnerExit.
//
// A process of its own, built only in Release configurations without a sanitizer
// (cmake/IsolineWasmtimeThreadsRunner.cmake): the archive is Rust's, built against the release CRT, and no
// Isoline test binary links it. It links no Isoline library, so that a CI lane builds it alone; the constants
// it shares with tests/differential/ThreadsObservation.hpp are held equal by the client's test, which runs it
// against the reference engine's answers (Differential.threadsT2RaceFreeMatchesWasmtime).
//
// The settings after the protocol's arguments configure Wasmtime as a row of the compiled bar asks (P21 D13):
// `signals-based-traps=n` for explicit bounds checks, as the compiled engine's own, and
// `cranelift.<flag>=<value>` for one of Cranelift's flags, `cranelift.has_lse=false` for the arm64 LL/SC
// rows. SettingRows names them.
#include <core/platform/NativeFileSystem.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <wasmtime.h>

namespace
{

/// The export each agent calls with its index (ThreadsObservation.hpp's ThreadsAgentExport).
constexpr auto AgentExport = std::string_view { "agent" };
/// The shared memory: imported as env.mem, or defined and exported as mem (ThreadsMemoryModule, -Name).
constexpr auto MemoryModule = std::string_view { "env" };
constexpr auto MemoryName = std::string_view { "mem" };
/// Its pages: one first, at most this many (ThreadsMaximumPages).
constexpr auto MaximumPages = uint64_t { 4 };
/// The i64 digests an agent returns (AgentResultCount).
constexpr auto AgentResults = std::size_t { 5 };
/// The bytes of a page.
constexpr auto PageBytes = uint64_t { 64 } << 10U;

/// The runner's exit statuses, which the client tells apart (WasmtimeThreadsRunner.hpp's
/// ThreadsRunnerErrorRows).
enum class ThreadsRunnerExit : uint8_t
{
    Answered = 0, ///< Every agent ended; the answer is on standard output.
    Failed = 1,   ///< The module did not compile or instantiate, or an agent's call failed without a trap.
    Usage = 2,    ///< The arguments are not the protocol's.
    Deadline = 3, ///< The agents ran past the deadline and were interrupted: no answer.
};

/// One feature of Wasmtime's configuration: the cut's (WasmtimeOracle.cpp's CutFeatures), the threads
/// proposal's, and what makes a run comparable and stoppable.
struct ConfigRow
{
    void (*set)(wasm_config_t*, bool);
    std::string_view why;
};

constexpr auto ConfigRows = std::to_array<ConfigRow>({
    { &wasmtime_config_wasm_threads_set, "the threads proposal" },
    { &wasmtime_config_shared_memory_set, "the shared memory every agent imports" },
    { &wasmtime_config_wasm_tail_call_set, "the cut: tail calls" },
    { &wasmtime_config_wasm_function_references_set, "the cut: typed function references" },
    { &wasmtime_config_wasm_exceptions_set, "the cut: exception handling" },
    { &wasmtime_config_wasm_multi_memory_set, "the cut: multiple memories" },
    { &wasmtime_config_wasm_memory64_set, "the cut: 64-bit memories" },
    { &wasmtime_config_wasm_relaxed_simd_set, "the cut: relaxed SIMD" },
    { &wasmtime_config_wasm_relaxed_simd_deterministic_set, "relaxed SIMD's deterministic profile" },
    { &wasmtime_config_wasm_wide_arithmetic_set, "the cut: wide arithmetic" },
    { &wasmtime_config_wasm_custom_page_sizes_set, "the cut: custom page sizes" },
    { &wasmtime_config_wasm_compact_imports_set, "the cut: compact imports" },
    { &wasmtime_config_cranelift_nan_canonicalization_set, "canonical NaNs, as the oracle's command line" },
    { &wasmtime_config_epoch_interruption_set, "the deadline: an epoch tick interrupts every agent" },
});

/// Why the command line's setting was refused.
enum class SettingError : uint8_t
{
    NoValue,     ///< It has no `=`.
    UnknownName, ///< No row of SettingRows names it.
    BadValue,    ///< Its row does not take the value.
};

/// What the usage message says of each SettingError, by its value.
constexpr auto SettingErrorMessages = std::to_array<std::string_view>({
    "is not <name>=<value>",
    "names no setting (signals-based-traps, cranelift.<flag>)",
    "has a value its setting does not take",
});

static_assert(SettingErrorMessages.size() == std::to_underlying(SettingError::BadValue) + 1U,
              "SettingErrorMessages must hold one message per SettingError");

/// A setting the command line may add: its name before the `=`, and how its value configures Wasmtime.
struct SettingRow
{
    std::string_view prefix; ///< The name, or for a family of settings the start of every name in it.
    /// Applies the value; or SettingError::BadValue (UnknownName for a name the family does not hold).
    std::expected<void, SettingError> (*apply)(wasm_config_t*, std::string_view name, std::string_view value);
};

/// Whether @p value is a yes/no word of Wasmtime's command line, and which.
[[nodiscard]] std::optional<bool> yesNoOf(std::string_view value)
{
    if (value == "y" || value == "yes" || value == "true")
        return true;
    if (value == "n" || value == "no" || value == "false")
        return false;
    return std::nullopt;
}

constexpr auto CraneliftPrefix = std::string_view { "cranelift." };

constexpr auto SettingRows = std::to_array<SettingRow>({
    { "signals-based-traps",
      [](wasm_config_t* config, std::string_view name, std::string_view value)
          -> std::expected<void, SettingError> {
          if (name != "signals-based-traps")
              return std::unexpected { SettingError::UnknownName };
          auto const enabled = yesNoOf(value);
          if (!enabled)
              return std::unexpected { SettingError::BadValue };
          wasmtime_config_signals_based_traps_set(config, *enabled);
          return {};
      } },
    { CraneliftPrefix,
      [](wasm_config_t* config, std::string_view name, std::string_view value)
          -> std::expected<void, SettingError> {
          auto const flag = std::string { name.substr(CraneliftPrefix.size()) };
          if (flag.empty())
              return std::unexpected { SettingError::UnknownName };
          wasmtime_config_cranelift_flag_set(config, flag.c_str(), std::string { value }.c_str());
          return {};
      } },
});

/// Applies the setting @p text (`<name>=<value>`) to @p config.
/// @return Nothing; or why no row of SettingRows took it.
[[nodiscard]] std::expected<void, SettingError> applySetting(wasm_config_t* config, std::string_view text)
{
    auto const equals = text.find('=');
    if (equals == std::string_view::npos)
        return std::unexpected { SettingError::NoValue };
    auto const name = text.substr(0, equals);
    auto const value = text.substr(equals + 1);
    auto const row = std::ranges::find_if(
        SettingRows, [name](SettingRow const& setting) { return name.starts_with(setting.prefix); });
    if (row == SettingRows.end())
        return std::unexpected { SettingError::UnknownName };
    return row->apply(config, name, value);
}

/// The message Wasmtime's trap prefixes, as the oracle's command line reads it.
constexpr auto TrapPrefix = std::string_view { "wasm trap: " };

template <auto Delete>
struct Deleter
{
    template <typename T>
    void operator()(T* pointer) const noexcept
    {
        Delete(pointer);
    }
};

using Engine = std::unique_ptr<wasm_engine_t, Deleter<&wasm_engine_delete>>;
using Module = std::unique_ptr<wasmtime_module_t, Deleter<&wasmtime_module_delete>>;
using Store = std::unique_ptr<wasmtime_store_t, Deleter<&wasmtime_store_delete>>;
using Linker = std::unique_ptr<wasmtime_linker_t, Deleter<&wasmtime_linker_delete>>;
using SharedMemory = std::unique_ptr<wasmtime_sharedmemory_t, Deleter<&wasmtime_sharedmemory_delete>>;
using Error = std::unique_ptr<wasmtime_error_t, Deleter<&wasmtime_error_delete>>;
using Trap = std::unique_ptr<wasm_trap_t, Deleter<&wasm_trap_delete>>;
using MemoryType = std::unique_ptr<wasm_memorytype_t, Deleter<&wasm_memorytype_delete>>;

/// What a byte vector Wasmtime filled says, the vector freed.
[[nodiscard]] std::string textOf(wasm_byte_vec_t& bytes)
{
    auto text = std::string { bytes.data, bytes.size };
    wasm_byte_vec_delete(&bytes);
    return text;
}

[[nodiscard]] std::string messageOf(Error const& error)
{
    auto bytes = wasm_byte_vec_t {};
    wasmtime_error_message(error.get(), &bytes);
    return textOf(bytes);
}

/// A trap's message as the client maps it: the text after TrapPrefix on its line, or else its first line.
[[nodiscard]] std::string messageOf(Trap const& trap)
{
    auto bytes = wasm_byte_vec_t {};
    wasm_trap_message(trap.get(), &bytes);
    auto const text = textOf(bytes);
    auto const at = text.find(TrapPrefix);
    auto const start = at == std::string::npos ? 0 : at + TrapPrefix.size();
    auto const end = text.find('\n', start);
    return text.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

[[nodiscard]] std::optional<uint64_t> numberOf(std::string_view word)
{
    auto value = uint64_t { 0 };
    auto const [end, error] = std::from_chars(word.data(), word.data() + word.size(), value);
    if (error != std::errc {} || end != word.data() + word.size())
        return std::nullopt;
    return value;
}

[[nodiscard]] std::optional<std::vector<uint8_t>> readFile(char const* path)
{
    auto const text = core::platform::NativeFileSystem::instance().readFile(path);
    if (!text)
        return std::nullopt;
    return std::vector<uint8_t> { text->begin(), text->end() };
}

/// FNV-1a, 64 bits (ThreadsObservation.hpp's digestOf()).
[[nodiscard]] uint64_t digestOf(std::span<uint8_t const> bytes) noexcept
{
    auto digest = uint64_t { 0xCBF2'9CE4'8422'2325 };
    for (auto const byte: bytes)
        digest = (digest ^ byte) * uint64_t { 0x100'0000'01B3 };
    return digest;
}

/// How one agent's call ended.
enum class AgentEnd : uint8_t
{
    NotRun,      ///< No thread called it: the runner's own fault, never an answer.
    Returned,    ///< It returned its digests.
    Trapped,     ///< It trapped: the detail is Wasmtime's message.
    Interrupted, ///< The deadline's epoch tick ended it.
    Failed,      ///< The call failed without a trap: the detail says why.
};

/// One agent's call: how it ended, and what it left.
struct AgentOutcome
{
    AgentEnd end = AgentEnd::NotRun;
    std::array<uint64_t, AgentResults> results {}; ///< Its digests, where it returned.
    std::string detail;                            ///< The trap's message, or the failure's.
};

/// One agent: its store and the instance its call runs in.
struct Agent
{
    Store store;
    wasmtime_instance_t instance {};
};

[[nodiscard]] AgentOutcome callAgent(Agent& agent, uint32_t index)
{
    auto outcome = AgentOutcome {};
    auto* const context = wasmtime_store_context(agent.store.get());
    auto item = wasmtime_extern_t {};
    if (!wasmtime_instance_export_get(context, &agent.instance, AgentExport.data(), AgentExport.size(), &item)
        || item.kind != WASMTIME_EXTERN_FUNC)
    {
        return { .end = AgentEnd::Failed, .detail = "the module exports no agent function" };
    }
    auto argument = wasmtime_val_t {};
    argument.kind = WASMTIME_I32;
    argument.of.i32 = static_cast<int32_t>(index);
    auto results = std::array<wasmtime_val_t, AgentResults> {};
    wasm_trap_t* rawTrap = nullptr;
    auto const error = Error { wasmtime_func_call(
        context, &item.of.func, &argument, 1, results.data(), results.size(), &rawTrap) };
    auto const trap = Trap { rawTrap };
    if (error)
    {
        return { .end = AgentEnd::Failed, .detail = messageOf(error) };
    }
    if (trap)
    {
        auto code = wasmtime_trap_code_t {};
        auto const isInterrupt =
            wasmtime_trap_code(trap.get(), &code) && code == WASMTIME_TRAP_CODE_INTERRUPT;
        return { .end = isInterrupt ? AgentEnd::Interrupted : AgentEnd::Trapped, .detail = messageOf(trap) };
    }
    outcome.end = AgentEnd::Returned;
    for (auto const result: std::views::iota(std::size_t { 0 }, AgentResults))
        outcome.results[result] = static_cast<uint64_t>(results[result].of.i64);
    return outcome;
}

/// The run's answer: every agent's outcome, and the wall clock of their calls.
struct Run
{
    std::vector<AgentOutcome> outcomes;
    std::chrono::nanoseconds wallClock {};
};

/// Runs every agent on a thread of its own, started in an order the seed rotates, all released at once;
/// past @p deadline the engine's epoch ticks, which interrupts every one. Each agent's store is entered by
/// its one thread only: a store is not Sync, and two threads in one store corrupt its activation records
/// (the unwinder then panics on a null entry frame pointer, stackwalk.rs's assert_ne!(trampoline_fp, 0)).
[[nodiscard]] Run runAgents(wasm_engine_t* engine,
                            std::span<Agent> agents,
                            uint64_t seed,
                            std::chrono::milliseconds deadline)
{
    auto run = Run { .outcomes = std::vector<AgentOutcome>(agents.size()) };
    auto mutex = std::mutex {};
    auto changed = std::condition_variable {};
    auto isReleased = false;
    auto ready = std::size_t { 0 };
    auto finished = std::size_t { 0 };
    auto threads = std::vector<std::thread> {};
    threads.reserve(agents.size());
    // Reduced first: (turn + seed) wraps for a seed near 2^64 and would start one agent twice, another never.
    auto const rotation = static_cast<std::size_t>(seed % agents.size());
    for (auto const turn: std::views::iota(std::size_t { 0 }, agents.size()))
    {
        auto const index = (turn + rotation) % agents.size();
        threads.emplace_back([&, index] {
            {
                auto lock = std::unique_lock { mutex };
                ++ready;
                changed.notify_all();
                changed.wait(lock, [&] { return isReleased; });
            }
            run.outcomes[index] = callAgent(agents[index], static_cast<uint32_t>(index));
            auto const lock = std::scoped_lock { mutex };
            ++finished;
            changed.notify_all();
        });
    }
    auto lock = std::unique_lock { mutex };
    changed.wait(lock, [&] { return ready == agents.size(); });
    auto const start = std::chrono::steady_clock::now();
    isReleased = true;
    changed.notify_all();
    if (!changed.wait_for(lock, deadline, [&] { return finished == agents.size(); }))
        wasmtime_engine_increment_epoch(engine);
    changed.wait(lock, [&] { return finished == agents.size(); });
    run.wallClock = std::chrono::steady_clock::now() - start;
    lock.unlock();
    for (auto& thread: threads)
        thread.join();
    return run;
}

[[nodiscard]] int exitWith(ThreadsRunnerExit status)
{
    return static_cast<int>(std::to_underlying(status));
}

[[nodiscard]] int fail(std::string_view what)
{
    std::println(stderr, "wasmtime-threads-runner: {}", what);
    return exitWith(ThreadsRunnerExit::Failed);
}

} // namespace

int main(int argc, char** argv)
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    auto const protocolArguments = arguments.size() >= 5;
    auto const agentCount = protocolArguments ? numberOf(arguments[2]) : std::nullopt;
    auto const seed = protocolArguments ? numberOf(arguments[3]) : std::nullopt;
    auto const deadline = protocolArguments ? numberOf(arguments[4]) : std::nullopt;
    auto* const config = wasm_config_new();
    for (auto const& row: ConfigRows)
        row.set(config, true);
    auto refused = std::optional<std::string> {};
    for (auto const* text: protocolArguments ? arguments.subspan(5) : arguments.subspan(0, 0))
        if (auto const applied = applySetting(config, text); !applied && !refused)
            refused = std::format(
                "the setting {} {}", text, SettingErrorMessages[std::to_underlying(applied.error())]);
    if (!agentCount || *agentCount == 0 || !seed || !deadline || refused)
    {
        wasm_config_delete(config);
        if (refused)
            std::println(stderr, "wasmtime-threads-runner: {}", *refused);
        std::println(
            stderr,
            "usage: wasmtime-threads-runner <module> <agents> <seed> <deadline-ms> [<setting>=<value> ...]");
        return exitWith(ThreadsRunnerExit::Usage);
    }
    auto const engine = Engine { wasm_engine_new_with_config(config) };
    if (!engine)
        return fail("the engine's configuration was refused");
    auto const bytes = readFile(arguments[1]);
    if (!bytes)
        return fail(std::format("cannot read {}", arguments[1]));
    wasmtime_module_t* rawModule = nullptr;
    if (auto const error =
            Error { wasmtime_module_new(engine.get(), bytes->data(), bytes->size(), &rawModule) })
        return fail(std::format("the module did not compile: {}", messageOf(error)));
    auto const module = Module { rawModule };

    wasm_memorytype_t* rawType = nullptr;
    if (auto const error =
            Error { wasmtime_memorytype_new(1, true, MaximumPages, false, true, 16, &rawType) })
        return fail(messageOf(error));
    auto const type = MemoryType { rawType };
    wasmtime_sharedmemory_t* rawMemory = nullptr;
    if (auto const error = Error { wasmtime_sharedmemory_new(engine.get(), type.get(), &rawMemory) })
        return fail(messageOf(error));
    auto const memory = SharedMemory { rawMemory };

    // Every store made and instantiated here, before any agent runs, as the reference's harness does.
    auto agents = std::vector<Agent>(*agentCount);
    for (auto& agent: agents)
    {
        agent.store = Store { wasmtime_store_new(engine.get(), nullptr, nullptr) };
        auto* const context = wasmtime_store_context(agent.store.get());
        wasmtime_context_set_epoch_deadline(context, 1);
        auto const linker = Linker { wasmtime_linker_new(engine.get()) };
        auto item = wasmtime_extern_t {};
        item.kind = WASMTIME_EXTERN_SHAREDMEMORY;
        item.of.sharedmemory = memory.get();
        if (auto const error = Error { wasmtime_linker_define(linker.get(),
                                                              context,
                                                              MemoryModule.data(),
                                                              MemoryModule.size(),
                                                              MemoryName.data(),
                                                              MemoryName.size(),
                                                              &item) })
            return fail(messageOf(error));
        wasm_trap_t* rawTrap = nullptr;
        auto const error = Error { wasmtime_linker_instantiate(
            linker.get(), context, module.get(), &agent.instance, &rawTrap) };
        auto const trap = Trap { rawTrap };
        if (error)
            return fail(std::format("the module did not instantiate: {}", messageOf(error)));
        if (trap)
            return fail(std::format("the module's start trapped: {}", messageOf(trap)));
    }

    auto const run = runAgents(engine.get(), agents, *seed, std::chrono::milliseconds { *deadline });
    if (std::ranges::contains(run.outcomes, AgentEnd::Interrupted, &AgentOutcome::end))
    {
        std::println(stderr, "wasmtime-threads-runner: past the deadline of {} ms", *deadline);
        return exitWith(ThreadsRunnerExit::Deadline);
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, run.outcomes.size()))
    {
        auto const& outcome = run.outcomes[index];
        if (outcome.end == AgentEnd::NotRun)
            return fail(std::format("agent {} was never started", index));
        if (outcome.end == AgentEnd::Failed)
            return fail(outcome.detail);
    }

    // The program's own memory, where it defines one and exports it; the imported one otherwise.
    auto* const firstContext = wasmtime_store_context(agents.front().store.get());
    auto exported = wasmtime_extern_t {};
    auto const* shared = memory.get();
    if (wasmtime_instance_export_get(
            firstContext, &agents.front().instance, MemoryName.data(), MemoryName.size(), &exported)
        && exported.kind == WASMTIME_EXTERN_SHAREDMEMORY)
        shared = exported.of.sharedmemory;
    auto const contents = std::span { reinterpret_cast<uint8_t const*>(wasmtime_sharedmemory_data(shared)),
                                      wasmtime_sharedmemory_data_size(shared) };

    for (auto const index: std::views::iota(std::size_t { 0 }, run.outcomes.size()))
    {
        auto const& outcome = run.outcomes[index];
        if (outcome.end == AgentEnd::Trapped)
        {
            std::println("agent {} trap {}", index, outcome.detail);
            continue;
        }
        std::print("agent {} ok", index);
        for (auto const result: outcome.results)
            std::print(" {}", result);
        std::println();
    }
    std::println("memory {} {}", contents.size() / PageBytes, digestOf(contents));
    std::println("time {}", run.wallClock.count());
    if (exported.kind == WASMTIME_EXTERN_SHAREDMEMORY)
        wasmtime_sharedmemory_delete(exported.of.sharedmemory);
    return exitWith(ThreadsRunnerExit::Answered);
}
