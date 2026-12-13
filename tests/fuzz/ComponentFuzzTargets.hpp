// SPDX-License-Identifier: Apache-2.0
#pragma once

// What each component fuzz target does with one input, as a library its executables share: the decoder's
// (decode, encode back, validate with the fake core validator, plan), the canonical lift's (fixed types
// over fuzzed core values and memory) and the text reader's (text, its pool, the binary). Each is a
// function of the input alone, returning the finding it made, if any: a crash or a sanitizer report is a
// finding too, which the process reports itself. Neither function allocates past the caps it sets, so a
// target that grows past libFuzzer's RSS limit or timeout has found a bound broken.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace isoline::runtime
{
// Declared, not included: the canary target links this header's mains without Isoline's library.
enum class ExecutionEngine : uint8_t;
} // namespace isoline::runtime

namespace isoline::fuzz::component
{

/// What a fuzz target's executable is: its name and what it does with one input.
struct ComponentFuzzTarget
{
    std::string_view name; ///< The executable's name, which its reports start with.
    /// Runs one input.
    /// @return Nothing, or the finding, as the lines to print.
    std::expected<void, std::string> (*run)(std::span<std::byte const> input);
};

/// The target this executable is: defined by its source (ComponentDecodeFuzzer.cpp and its siblings).
extern ComponentFuzzTarget const thisTarget;

/// The status a replay exits with at the first finding.
inline constexpr auto ExitFinding = 1;

/// The status a replay exits with when a file it is given cannot be read.
inline constexpr auto ExitUsage = 2;

/// component_decode: decodes @p input as a component under the WASI 0.3 features; a component that
/// decodes must encode to bytes that decode to the same encoding (the canonical form is a fixed point),
/// validate with the fake core validator or be refused, and once valid plan into one plan per component.
/// @param input The bytes.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runDecode(std::span<std::byte const> input);

/// component_lift: lifts one of a fixed table of signatures (LiftSignatures) from fuzzed core values and
/// a fuzzed memory of a fuzzed pointer type, in a fuzzed string encoding, under a budget of a mebibyte. A
/// lift that succeeds must hold exactly what it charged, lower again into a fresh memory and lift back to
/// equal values, and give its charge back when destroyed.
///
/// The input, in order: one byte naming the signature; one the string encoding, whose bit 7 selects a
/// 64-bit memory (🐘: i64 pointers and lengths); MaxFlatParams core values of eight little-endian bytes
/// each (each cut to its kind's width); and the memory's bytes. What is missing is zero.
/// @param input The bytes.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runLift(std::span<std::byte const> input);

/// component_text: compiles @p input as text whose forms may be components; a component it reads must
/// decode under every component feature, and encode back to the same bytes. A binary form is exempt: it
/// compiles to its bytes as they are, which the decode target covers.
/// @param input The text's bytes.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runText(std::span<std::byte const> input);

/// The component forms of a `.wast` script, the text target's seeds: each `(component …)` at its top level,
/// and each a command at its top level holds (`assert_invalid`, `assert_malformed`, …), in order. A form
/// nested in another is part of that one, not a seed of its own.
/// @param script The script's text.
/// @return Each form's text, as the script spells it; none for a script that does not parse.
[[nodiscard]] std::vector<std::string_view> componentForms(std::string_view script);

/// What one component_async input runs (AsyncScenarios): each a sync-typed export of the guest, which runs
/// threads, streams and futures of its own, or the host's, to its result.
enum class AsyncScenario : uint8_t
{
    StreamPingPong,     ///< Two threads pass a byte back and forth over two streams, a round each.
    FutureRelay,        ///< A value passes through a chain of futures, one thread a hop, each adding one.
    CancelRace,         ///< A read races a writer thread's chunks and is cancelled after some yields.
    ForwardChain,       ///< A writer's bytes pass through a chain of stream.forward hops to the reader.
    CooperativeYield,   ///< Threads yield to each other, logging the order they ran in.
    HostStreamDeferred, ///< The guest reads a host stream whose producer answers Pending, waking next turn.
};

/// The most parameters an AsyncScenarios row takes.
inline constexpr auto MaxAsyncParameters = std::size_t { 3 };

/// One parameter of a scenario: an input byte, clamped to [least, most]; fallback when the input is short.
struct AsyncParameter
{
    std::string_view name; ///< What it counts, as the docs name it; empty for a parameter the row has not.
    uint8_t least = 0;     ///< The smallest value.
    uint8_t most = 0;      ///< The largest value.
    uint8_t fallback = 0;  ///< The value of a missing byte.
};

/// One row of AsyncScenarios: a scenario, the guest's export that runs it, and its parameters.
struct AsyncScenarioRow
{
    AsyncScenario scenario;      ///< The scenario.
    std::string_view exportName; ///< The guest's export (ComponentAsyncTargets.cpp), u32 (u32, u32, u32).
    std::array<AsyncParameter, MaxAsyncParameters> parameters; ///< Its parameters, in argument order.
};

/// Every AsyncScenario, in enumerator order; a new scenario is a row and an export of the guest.
inline constexpr auto AsyncScenarios = std::to_array<AsyncScenarioRow>({
    { .scenario = AsyncScenario::StreamPingPong,
      .exportName = "ping-pong",
      .parameters = { { { .name = "rounds", .least = 1, .most = 16, .fallback = 3 } } } },
    { .scenario = AsyncScenario::FutureRelay,
      .exportName = "future-relay",
      .parameters = { { { .name = "value", .least = 0, .most = 255, .fallback = 7 },
                        { .name = "hops", .least = 1, .most = 4, .fallback = 2 } } } },
    { .scenario = AsyncScenario::CancelRace,
      .exportName = "cancel-race",
      .parameters = { { { .name = "length", .least = 1, .most = 32, .fallback = 8 },
                        { .name = "yields", .least = 0, .most = 8, .fallback = 1 },
                        { .name = "chunk", .least = 1, .most = 8, .fallback = 2 } } } },
    { .scenario = AsyncScenario::ForwardChain,
      .exportName = "forward-chain",
      .parameters = { { { .name = "length", .least = 1, .most = 32, .fallback = 5 },
                        { .name = "hops", .least = 1, .most = 4, .fallback = 2 } } } },
    { .scenario = AsyncScenario::CooperativeYield,
      .exportName = "yield",
      .parameters = { { { .name = "threads", .least = 1, .most = 6, .fallback = 2 },
                        { .name = "rounds", .least = 1, .most = 8, .fallback = 3 } } } },
    { .scenario = AsyncScenario::HostStreamDeferred,
      .exportName = "host-stream",
      .parameters = { { { .name = "length", .least = 0, .most = 64, .fallback = 6 },
                        { .name = "chunk", .least = 1, .most = 16, .fallback = 4 },
                        { .name = "pendings", .least = 0, .most = 3, .fallback = 1 } } } },
});

/// What a component_async input asks for (decodeAsyncInput()).
struct AsyncInput
{
    uint64_t seed = 0;                                      ///< SchedulingOrder::SeededRandom's seed.
    AsyncScenario scenario = AsyncScenario::StreamPingPong; ///< The scenario.
    std::array<uint32_t, MaxAsyncParameters> parameters {}; ///< Its parameters, clamped; 0 past the row's.

    bool operator==(AsyncInput const&) const = default;
};

/// Decodes a component_async input: the first 8 bytes, little-endian, are the seed; the next names an
/// AsyncScenarios row, modulo their count; the rest are the row's parameters, one byte each, each clamped
/// to its range (least + byte % (most - least + 1)). What is missing is 0, the first row and the fallbacks.
/// @param input The bytes.
/// @return What they ask for.
[[nodiscard]] AsyncInput decodeAsyncInput(std::span<std::byte const> input) noexcept;

/// Runs @p input's scenario on one engine, in a store of its own whose ticks are ordered by the input's seed,
/// and drops the store; the store's live bytes must be back where they started.
/// @param input The scenario.
/// @param engine The engine.
/// @return The outcome, as text to compare: the result's value, or the trap's message; or the oracle it
///         broke, or the step that failed.
[[nodiscard]] std::expected<std::string, std::string> runAsyncOn(AsyncInput const& input,
                                                                 isoline::runtime::ExecutionEngine engine);

/// component_async: the first 8 bytes seed SchedulingOrder::SeededRandom; the next names an AsyncScenarios
/// row (stream ping-pong, future relay, cancel race, forward chain, cooperative-thread yield, host stream
/// with a deferred producer); the rest are the scenario's parameters (copy lengths, cancel points, thread
/// count), each clamped to its row's range (decodeAsyncInput()). The scenario runs on every engine the build
/// has, under the same seed (runAsyncOn()); the oracle is that all agree on the trap message or the result
/// values, and that each store's live bytes return to their start when it is dropped.
/// @param input The bytes.
/// @return Nothing, or the oracle it broke.
[[nodiscard]] std::expected<void, std::string> runAsync(std::span<std::byte const> input);

} // namespace isoline::fuzz::component
