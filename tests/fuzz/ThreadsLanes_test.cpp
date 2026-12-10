// SPDX-License-Identifier: Apache-2.0
#include <core/Clock.hpp>
#include <core/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "FuzzTargets.hpp"
#include "FuzzTools.hpp"
#include "ThreadsGenerator.hpp"
#include "ThreadsLanes.hpp"
#include "testing/ThreadsCorpus.hpp"
#include <DifferentialRunner.hpp>
#include <ProcessRunner.hpp>
#include <ThreadsObservation.hpp>
#include <ThreadsRunner.hpp>
#include <WasmtimeOracle.hpp>
#include <WasmtimeThreadsRunner.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/EnvironmentNumber.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <testing/RecordedRunner.hpp>
#include <testing/ScratchDirectory.hpp>

using isoline::differential::AgentResult;
using isoline::differential::compareThreads;
using isoline::differential::DirectoryModuleFiles;
using isoline::differential::everyThreadsField;
using isoline::differential::observeThreads;
using isoline::differential::ProcessRunner;
using isoline::differential::ThreadsExecution;
using isoline::differential::ThreadsField;
using isoline::differential::ThreadsObservation;
using isoline::differential::ThreadsParticipant;
using isoline::differential::threadsParticipants;
using isoline::differential::ThreadsProgram;
using isoline::differential::ThreadsRunConfig;
using isoline::differential::WasmtimeOracle;
using isoline::differential::WasmtimeThreadsRunner;
using isoline::fuzz::compileThreadsText;
using isoline::fuzz::runThreadsLane;
using isoline::fuzz::runThreadsProgram;
using isoline::fuzz::splitDifferentialInput;
using isoline::fuzz::ThreadsLane;
using isoline::fuzz::ThreadsLaneRow;
using isoline::fuzz::ThreadsLanes;
using isoline::fuzz::ThreadsOracles;
using isoline::fuzz::ThreadsShape;
using isoline::fuzz::ThreadsTally;
using isoline::fuzz::testing::threadsCorpusInput;

namespace
{

[[nodiscard]] ThreadsLaneRow const& laneOf(ThreadsLane lane)
{
    return ThreadsLanes[std::to_underlying(lane)];
}

/// Runs corpus inputs [@p first, @p last) in @p lane on every engine; every one must agree. Where CMake
/// splits a case into ctest entries (isolineThreadsLanesApartCases), each entry takes every
/// ISOLINE_FUZZ_SEED_PARTS-th input from the ISOLINE_FUZZ_SEED_PART-th; unset, every input.
void requireLaneAgrees(ThreadsLane lane, uint64_t first, uint64_t last, ThreadsOracles const& oracles = {})
{
    auto const parts = isoline::execution::testing::numberFromEnvironment("ISOLINE_FUZZ_SEED_PARTS", 1);
    auto const part = isoline::execution::testing::numberFromEnvironment("ISOLINE_FUZZ_SEED_PART", 0);
    REQUIRE(part < parts);
    for (auto const index: std::views::iota(first, last))
    {
        if (index % parts != part)
            continue;
        auto const input = threadsCorpusInput(index);
        auto const outcome = runThreadsLane(splitDifferentialInput(input), laneOf(lane), oracles);
        if (!outcome)
        {
            INFO("corpus input " << index << ": " << outcome.error().participant << " differs in "
                                 << outcome.error().field << ": expected " << outcome.error().expected
                                 << ", actual " << outcome.error().actual);
            FAIL();
        }
    }
}

/// Replaces each line of @p text whose instruction is @p from (indentation aside) by the lines @p to.
[[nodiscard]] std::string replaceInstruction(std::string_view text,
                                             std::string_view from,
                                             std::string_view to)
{
    auto result = std::string {};
    for (auto const range: std::views::split(text, '\n'))
    {
        auto const line = std::string_view { range.begin(), range.end() };
        auto const start = std::min(line.find_first_not_of(' '), line.size());
        if (line.substr(start) == from)
            result += to;
        else
            result += line;
        result += '\n';
    }
    return result;
}

/// A test-only engine: the reference, but its xchg returns the new value, not the old one.
[[nodiscard]] std::string xchgReturnsTheNewValue(std::string_view text)
{
    auto rewritten =
        replaceInstruction(text,
                           "i32.atomic.rmw.xchg",
                           "local.set $xi32\nlocal.get $xi32\ni32.atomic.rmw.xchg\ndrop\nlocal.get $xi32");
    return replaceInstruction(rewritten,
                              "i64.atomic.rmw.xchg",
                              "local.set $xi64\nlocal.get $xi64\ni64.atomic.rmw.xchg\ndrop\nlocal.get $xi64");
}

/// A test-only engine: the reference, but its wait32 reports "ok" as "not-equal" and back.
[[nodiscard]] std::string waitResultsFlipped(std::string_view text)
{
    return replaceInstruction(text, "memory.atomic.wait32", "memory.atomic.wait32\ni32.const 1\ni32.xor");
}

/// The first divergence the participants @p engines find over the T1 corpus's first @p inputs inputs.
[[nodiscard]] std::optional<isoline::differential::Divergence> firstT1Divergence(
    std::span<ThreadsParticipant const> engines, uint64_t inputs)
{
    for (auto const index: std::views::iota(uint64_t { 0 }, inputs))
    {
        auto const input = threadsCorpusInput(index);
        auto const split = splitDifferentialInput(input);
        auto const& row = laneOf(ThreadsLane::T1);
        auto const program = isoline::fuzz::generateThreadsModule(
            split.moduleEntropy, isoline::fuzz::threadsShapeFor(row, split.seed));
        if (auto const outcome = runThreadsProgram(row, program, split.seed, engines); !outcome)
            return outcome.error();
    }
    return std::nullopt;
}

/// Review Focus 1's rows: one agent parked (at a back-edge, in a wait) while the other grows the memory, and
/// then touching the pages the grow added. Each returns the five AgentResult digests.
constexpr auto GrowWhileParkedRows = std::to_array<std::string_view>({
    // Parked at a loop's back-edge: agent 0 reads the new page once memory.size says it is there.
    R"((module
  (import "env" "mem" (memory 1 4 shared))
  (func (export "agent") (param $id i32) (result i64 i64 i64 i64 i64)
    (local $plain i64) (local $grow i64) (local $i i32)
    local.get $id
    if
      i32.const 1
      memory.grow
      i64.extend_i32_s
      local.set $grow
      i32.const 65540
      i32.const 7
      i32.store
    else
      i32.const 24
      local.set $i
      loop $l
        memory.size
        i32.const 1
        i32.gt_u
        if
          local.get $plain
          i64.const 31
          i64.mul
          i32.const 65540
          i32.load
          i64.extend_i32_u
          i64.add
          local.set $plain
        end
        local.get $i
        i32.const 1
        i32.sub
        local.tee $i
        br_if $l
      end
    end
    local.get $plain
    i64.const 0
    i64.const 0
    i64.const 0
    local.get $grow))
)",
    // Parked in a wait: agent 0 then touches the new page, which traps when it woke before the grow.
    R"((module
  (import "env" "mem" (memory 1 4 shared))
  (func (export "agent") (param $id i32) (result i64 i64 i64 i64 i64)
    (local $plain i64) (local $wait i64) (local $notify i64) (local $grow i64)
    local.get $id
    if
      i32.const 1
      memory.grow
      i64.extend_i32_s
      local.set $grow
      i32.const 65544
      i32.const 9
      i32.store
      i32.const 0
      i32.const 1
      i32.atomic.store
      i32.const 0
      i32.const 1
      memory.atomic.notify
      i64.extend_i32_u
      local.set $notify
    else
      i32.const 0
      i32.const 0
      i64.const 1000000
      memory.atomic.wait32
      i64.extend_i32_u
      local.set $wait
      i32.const 65544
      i32.load
      i64.extend_i32_u
      local.set $plain
    end
    local.get $plain
    i64.const 0
    local.get $wait
    local.get $notify
    local.get $grow))
)",
    // Atomics on the pages a grow of two adds, by an agent looping while it happens.
    R"((module
  (import "env" "mem" (memory 1 4 shared))
  (func (export "agent") (param $id i32) (result i64 i64 i64 i64 i64)
    (local $atomic i64) (local $grow i64) (local $i i32)
    local.get $id
    if
      i32.const 2
      memory.grow
      i64.extend_i32_s
      local.set $grow
    else
      i32.const 16
      local.set $i
      loop $l
        local.get $atomic
        i64.const 31
        i64.mul
        i32.const 131072
        i64.const 3
        i64.atomic.rmw.add
        i64.add
        local.set $atomic
        local.get $i
        i32.const 1
        i32.sub
        local.tee $i
        br_if $l
      end
    end
    i64.const 0
    local.get $atomic
    i64.const 0
    i64.const 0
    local.get $grow))
)",
});

/// A single agent whose wait, on an unshared memory, lies out of bounds: Isoline checks sharing first and
/// traps ExpectedSharedMemory, Wasmtime checks bounds first and traps out of bounds.
[[nodiscard]] isoline::fuzz::ThreadsModule unsharedWaitOutOfBounds()
{
    auto const text = std::string_view { R"((module
  (memory (export "mem") 1 4)
  (func (export "agent") (param $id i32) (result i64 i64 i64 i64 i64)
    i32.const 65536
    i32.const 0
    i64.const 0
    memory.atomic.wait32
    drop
    i64.const 0
    i64.const 0
    i64.const 0
    i64.const 0
    i64.const 0))
)" };
    return isoline::fuzz::ThreadsModule { .shape = ThreadsShape::SingleAgent,
                                          .agents = 1,
                                          .text = std::string { text },
                                          .bytes = compileThreadsText(text),
                                          .sharing = isoline::binary::Sharing::Unshared };
}

/// What Wasmtime's command line prints for a call that trapped with @p message.
[[nodiscard]] isoline::differential::ProcessResult wasmtimeTrapped(std::string_view message)
{
    return isoline::differential::ProcessResult {
        .exitCode = 134,
        .standardOutput = {},
        .standardError =
            std::format("Error: failed to run main module `module.wasm`\n\nCaused by:\n    0: failed to "
                        "invoke `agent`\n    1: wasm trap: {}\n",
                        message)
    };
}

} // namespace

TEST_CASE("Differential.threadsT1EveryEngineMatchesReference", "[threading]")
{
    // 1,000 module and seed pairs under the interleaving scheduler: every interpreter dispatch, and the
    // compiled engine under each CPU feature set the host has, observes exactly what the reference does, the
    // schedule-dependent values and the steps included.
    requireLaneAgrees(ThreadsLane::T1, 0, 1'000);
}

TEST_CASE("Differential.threadsT2RaceFreeAgreesAcrossEngines", "[threading]")
{
    // Race-free programs on real threads, production code: every engine ends with the same memory and the
    // same schedule-independent results.
    requireLaneAgrees(ThreadsLane::T2, 0, 150);
}

TEST_CASE("Differential.threadsT2MaskExcludesScheduleDependentValues", "[threading]")
{
    auto const t2 = laneOf(ThreadsLane::T2).fields();
    auto const t1 = laneOf(ThreadsLane::T1).fields();
    for (auto const field: { ThreadsField::AtomicValues,
                             ThreadsField::WaitResults,
                             ThreadsField::NotifyCounts,
                             ThreadsField::GrowResults,
                             ThreadsField::Steps })
    {
        CHECK_FALSE(t2.contains(field));
        CHECK(t1.contains(field));
    }
    for (auto const field: { ThreadsField::Failure,
                             ThreadsField::Trap,
                             ThreadsField::Plain,
                             ThreadsField::MemoryPages,
                             ThreadsField::MemoryDigest })
        CHECK(t2.contains(field));
    CHECK(t1 == everyThreadsField());
    CHECK(laneOf(ThreadsLane::T2s).fields() == everyThreadsField());

    // Two runs that differ in each schedule-dependent value alone: T2 sees no difference, T1 each one.
    auto const base =
        ThreadsObservation { .agents = { { .trap = std::nullopt, .results = { 1, 2, 3, 4, 5 }, .steps = 6 } },
                             .memoryPages = 1,
                             .memoryDigest = 7 };
    for (auto const result: { AgentResult::AtomicValues,
                              AgentResult::WaitResults,
                              AgentResult::NotifyCounts,
                              AgentResult::GrowResults })
    {
        auto other = base;
        ++other.agents[0].results[std::to_underlying(result)];
        CHECK_FALSE(compareThreads(base, other, t2, "other").has_value());
        CHECK(compareThreads(base, other, t1, "other").has_value());
    }
    auto steps = base;
    ++steps.agents[0].steps;
    CHECK_FALSE(compareThreads(base, steps, t2, "other").has_value());
    auto const divergence = compareThreads(base, steps, t1, "other");
    REQUIRE(divergence.has_value());
    CHECK(divergence->field == "agent 0 steps");
    auto plain = base;
    ++plain.agents[0].results[std::to_underlying(AgentResult::Plain)];
    CHECK(compareThreads(base, plain, t2, "other").has_value());
}

TEST_CASE("Differential.threadsT2sSingleAgentUnrestricted", "[threading]")
{
    // One agent, the unrestricted generator, production code with no observer: everything exactly, steps
    // included; and Wasmtime's results and traps where ISOLINE_WASMTIME names it.
    auto const wasmtime = core::LiveEnvironment {}.get("ISOLINE_WASMTIME");
    auto const scratch =
        isoline::differential::testing::ScratchDirectory { std::filesystem::current_path() / "threads-t2s" };
    auto processes = ProcessRunner { scratch.path() };
    auto files = DirectoryModuleFiles { scratch.path() / "modules" };
    auto oracle = std::optional<WasmtimeOracle> {};
    if (wasmtime && !wasmtime->empty())
        oracle.emplace(*wasmtime, processes, files);
    else
        WARN("ISOLINE_WASMTIME is not set: T2s compares Isoline's engines alone");
    requireLaneAgrees(ThreadsLane::T2s,
                      0,
                      oracle ? 100 : 300,
                      ThreadsOracles { .singleAgent = oracle ? &*oracle : nullptr });
}

TEST_CASE("Differential.growWhileParkedSameOnEveryEngine", "[threading]")
{
    // Review Focus 1: an agent parked while another grows the memory sees the new length at its next access,
    // on every engine alike, under every seed; the rows' outcomes do vary with the seed, so the parked case
    // is reached.
    auto const participants = threadsParticipants();
    for (auto const rowIndex: std::views::iota(std::size_t { 0 }, GrowWhileParkedRows.size()))
    {
        auto const text = GrowWhileParkedRows[rowIndex];
        auto const bytes = compileThreadsText(text);
        auto const program = ThreadsProgram { .text = text, .bytes = bytes, .agents = 2 };
        auto outcomes = std::set<std::vector<uint64_t>> {};
        for (auto const seed: std::views::iota(uint64_t { 0 }, uint64_t { 64 }))
        {
            auto const config = ThreadsRunConfig { .execution = ThreadsExecution::Interleaved, .seed = seed };
            auto const expected = observeThreads(participants.front(), program, config);
            REQUIRE(expected.failure == isoline::differential::RunFailure::None);
            auto outcome = std::vector<uint64_t> { expected.agents[0].trap.has_value() };
            outcome.insert(
                outcome.end(), expected.agents[0].results.begin(), expected.agents[0].results.end());
            outcomes.insert(outcome);
            for (auto const& participant: std::span { participants }.subspan(1))
            {
                auto const divergence = compareThreads(expected,
                                                       observeThreads(participant, program, config),
                                                       everyThreadsField(),
                                                       participant.name);
                INFO("row " << rowIndex << ", seed " << seed);
                if (divergence)
                    FAIL_CHECK(divergence->participant << " differs in " << divergence->field << ": expected "
                                                       << divergence->expected << ", actual "
                                                       << divergence->actual);
            }
        }
        INFO("row " << rowIndex);
        CHECK(outcomes.size() > 1);
    }
    // And the generator's mode for it, in lane T1.
    auto const& row = laneOf(ThreadsLane::T1);
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 100 }))
    {
        auto const input = threadsCorpusInput(index);
        auto const split = splitDifferentialInput(input);
        auto const program =
            isoline::fuzz::generateThreadsModule(split.moduleEntropy, ThreadsShape::GrowWhileParked);
        auto const outcome = runThreadsProgram(row, program, split.seed, participants);
        INFO("corpus input " << index);
        if (!outcome)
            FAIL_CHECK(outcome.error().participant << " differs in " << outcome.error().field << ": expected "
                                                   << outcome.error().expected << ", actual "
                                                   << outcome.error().actual);
    }
}

TEST_CASE("Differential.threadsParticipantsRunEveryCompiledFeatureSet", "[threading]")
{
    // The lanes compare the compiled engine under each CPU feature set the host has: its own, and on an
    // arm64 host with LSE also without it, whose atomics are the LL/SC loops (D16).
    auto const participants = threadsParticipants();
    auto compiled = std::vector<std::string_view> {};
    for (auto const& participant: participants)
        if (participant.engine == isoline::runtime::ExecutionEngine::Compiled)
            compiled.push_back(participant.name);
    if (!isoline::execution::hostRunsCompiledCode())
    {
        CHECK(compiled.empty());
        return;
    }
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    auto expected = std::vector<std::string_view> { "compiled" };
    if (host.contains(isoline::compiler::machine::CpuFeature::Lse))
        expected.emplace_back("compiled.llsc");
    CHECK(compiled == expected);
}

TEST_CASE("Differential.injectedDivergenceIsFound", "[threading]")
{
    // A test-only engine that is wrong in one value is caught within the T1 corpus, in that value's field.
    auto const reference = threadsParticipants().front();
    SECTION("xchg returns the new value")
    {
        auto const engines = std::to_array<ThreadsParticipant>({ reference,
                                                                 { .name = "xchg-returns-new",
                                                                   .engine = reference.engine,
                                                                   .dispatch = reference.dispatch,
                                                                   .rewrite = &xchgReturnsTheNewValue } });
        auto const divergence = firstT1Divergence(engines, 200);
        REQUIRE(divergence.has_value());
        CHECK(divergence->participant == "xchg-returns-new");
        // The old value an xchg returns is schedule-dependent: it reaches the atomic values' digest, and now
        // and then the plain values.
        INFO(divergence->field);
        CHECK((divergence->field.ends_with("atomicValues") || divergence->field.ends_with("plain")));
    }
    SECTION("wait results")
    {
        auto const engines = std::to_array<ThreadsParticipant>({ reference,
                                                                 { .name = "wait-flipped",
                                                                   .engine = reference.engine,
                                                                   .dispatch = reference.dispatch,
                                                                   .rewrite = &waitResultsFlipped } });
        auto const divergence = firstT1Divergence(engines, 200);
        REQUIRE(divergence.has_value());
        CHECK(divergence->field.ends_with("waitResults"));
    }
}

TEST_CASE("Differential.threadsT2RaceFreeMatchesWasmtime", "[threading]")
{
    // Race-free programs on Wasmtime's C API, through the runner process: the schedule-independent fields
    // agree with the reference's. The runner is built only in Release configurations without a sanitizer
    // (D14); elsewhere this is skipped, saying so.
    auto const runner = core::LiveEnvironment {}.get(isoline::differential::WasmtimeThreadsRunnerVariable);
    if (!runner || runner->empty())
        SKIP("ISOLINE_WASMTIME_THREADS_RUNNER is not set: wasmtime-threads-runner is built only in Release "
             "configurations without a sanitizer");
    auto const scratch = isoline::differential::testing::ScratchDirectory { std::filesystem::current_path()
                                                                            / "threads-t2-wasmtime" };
    auto processes = ProcessRunner { scratch.path() };
    auto files = DirectoryModuleFiles { scratch.path() / "modules" };
    auto const client = WasmtimeThreadsRunner { *runner, processes, files };
    requireLaneAgrees(ThreadsLane::T2, 0, 100, ThreadsOracles { .agents = &client });
}

TEST_CASE("Differential.threadsRunnerStartsEveryAgentOnceUnderAnySeed", "[threading]")
{
    // The t2 smoke's finding (P21a Task 14a): the runner rotated its start order by (turn + seed) % agents,
    // which wraps for a seed near 2^64 — under 2^64 - 1 three agents started as 0, 0, 1, so agent 0's store
    // ran on two threads at once (Wasmtime's unwinder then panicked, stackwalk.rs:147) and agent 2 never
    // ran yet answered. Each agent grows the memory and returns its index: every one is started exactly
    // once, under the seeds that wrap and those that do not, repeated as the smoke did.
    auto const runner = core::LiveEnvironment {}.get(isoline::differential::WasmtimeThreadsRunnerVariable);
    if (!runner || runner->empty())
        SKIP("ISOLINE_WASMTIME_THREADS_RUNNER is not set: wasmtime-threads-runner is built only in Release "
             "configurations without a sanitizer");
    constexpr auto Text = std::string_view { R"((module
  (import "env" "mem" (memory 1 4 shared))
  (func (export "agent") (param $id i32) (result i64 i64 i64 i64 i64)
    i32.const 1
    memory.grow
    drop
    local.get $id
    i64.extend_i32_u
    i64.const 0
    i64.const 0
    i64.const 0
    i64.const 0))
)" };
    constexpr auto Agents = uint32_t { 3 };
    constexpr auto Repetitions = 100;
    auto const bytes = compileThreadsText(Text);
    auto const program = ThreadsProgram { .text = Text, .bytes = bytes, .agents = Agents };
    auto const scratch = isoline::differential::testing::ScratchDirectory { std::filesystem::current_path()
                                                                            / "threads-runner-start-order" };
    auto processes = ProcessRunner { scratch.path() };
    auto files = DirectoryModuleFiles { scratch.path() / "modules" };
    auto const client = WasmtimeThreadsRunner { *runner, processes, files };
    constexpr auto Max = std::numeric_limits<uint64_t>::max();
    for (auto const seed: { uint64_t { 0 }, uint64_t { 1 }, Max - 2, Max - 1, Max })
    {
        for ([[maybe_unused]] auto const repetition: std::views::iota(0, Repetitions))
        {
            INFO("seed " << seed << ", repetition " << repetition);
            auto const answer = client.run(program, seed);
            REQUIRE(answer.has_value());
            CHECK(answer->observation.memoryPages == 1 + Agents);
            for (auto const agent: std::views::iota(uint32_t { 0 }, Agents))
            {
                REQUIRE_FALSE(answer->observation.agents[agent].trap.has_value());
                CHECK(answer->observation.agents[agent].results[0] == agent);
            }
        }
    }
}

TEST_CASE("Differential.threadsRunnerProtocol", "[threading]")
{
    // The runner's client, its protocol and the T2 comparison, through the stand-in that speaks it with the
    // reference engine: race-free programs agree, and malformed output is refused.
    auto const standIn = core::LiveEnvironment {}.get("ISOLINE_THREADS_RUNNER_STANDIN");
    if (!standIn || standIn->empty())
        SKIP("ISOLINE_THREADS_RUNNER_STANDIN is not set (ctest sets it)");
    auto const scratch = isoline::differential::testing::ScratchDirectory { std::filesystem::current_path()
                                                                            / "threads-runner-protocol" };
    auto processes = ProcessRunner { scratch.path() };
    auto files = DirectoryModuleFiles { scratch.path() / "modules" };
    auto const client = WasmtimeThreadsRunner { *standIn, processes, files };
    requireLaneAgrees(ThreadsLane::T2, 0, 20, ThreadsOracles { .agents = &client });

    using isoline::differential::parseThreadsRunnerOutput;
    auto const parsed = parseThreadsRunnerOutput(
        "agent 0 ok 1 2 3 4 5\nagent 1 trap unaligned atomic\nmemory 2 99\ntime 1234\n", 2);
    REQUIRE(parsed.has_value());
    CHECK(parsed->wallClock == std::chrono::nanoseconds { 1234 });
    CHECK(parsed->observation.agents[0].results[4] == 5);
    CHECK(parsed->observation.agents[1].trap == isoline::runtime::TrapCode::UnalignedAtomic);
    CHECK(parsed->observation.memoryPages == 2);
    CHECK(parsed->observation.memoryDigest == 99);
    // A Windows runner's text-mode output ends each line in "\r\n".
    auto const crlf = parseThreadsRunnerOutput("agent 0 ok 1 2 3 4 5\r\nmemory 2 99\r\ntime 1234\r\n", 1);
    REQUIRE(crlf.has_value());
    CHECK(crlf->observation.agents[0].results[4] == 5);
    CHECK(crlf->observation.memoryDigest == 99);
    CHECK(crlf->wallClock == std::chrono::nanoseconds { 1234 });
    for (auto const output: { "agent 0 ok 1 2 3 4\nmemory 1 1\n",
                              "agent 1 ok 1 2 3 4 5\nmemory 1 1\n",
                              "agent 0 trap no such trap\nmemory 1 1\n",
                              "agent 0 ok 1 2 3 4 5\n",
                              "agent 0 ok 1 2 3 4 5\nmemory one 1\n",
                              "agent 0 sleeps\nmemory 1 1\n",
                              "agent 0 ok 1 2 3 4 5\nmemory 1 1\ntime soon\n" })
    {
        INFO(output);
        CHECK_FALSE(parseThreadsRunnerOutput(output, 1).has_value());
    }
    // A runner that fails is the runner's failure, not an observation.
    auto const failing = WasmtimeThreadsRunner { scratch.path() / "no-such-runner", processes, files };
    auto const program = isoline::fuzz::generateThreadsModule({}, ThreadsShape::RaceFree);
    auto const failed =
        failing.run({ .text = program.text, .bytes = program.bytes, .agents = program.agents }, 0);
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().fault() == isoline::differential::OracleFault::HarnessFault);
}

TEST_CASE("Differential.threadsRunnerTrapKeepsItsAgreeingCodes", "[threading]")
{
    // A runner's trap whose message maps to several codes agrees with the reference's trap of any of them,
    // as agreesWithOracle() lets it; a code outside the set still diverges.
    using isoline::runtime::TrapCode;
    auto const answer = isoline::differential::parseThreadsRunnerOutput(
        "agent 0 trap undefined element: out of bounds table access\nmemory 1 0\n", 1);
    REQUIRE(answer.has_value());
    for (auto const code: { TrapCode::OutOfBoundsTableAccess, TrapCode::UndefinedElement })
    {
        auto expected = answer->observation;
        expected.agents[0].trap = code;
        auto const reconciled = answer->reconciledWith(expected);
        CHECK(reconciled.agents[0].trap == code);
        CHECK_FALSE(compareThreads(expected,
                                   reconciled,
                                   isoline::differential::wasmtimeThreadsFields(),
                                   "wasmtime-threads-runner")
                        .has_value());
    }
    auto expected = answer->observation;
    expected.agents[0].trap = TrapCode::Unreachable;
    CHECK(compareThreads(expected,
                         answer->reconciledWith(expected),
                         isoline::differential::wasmtimeThreadsFields(),
                         "wasmtime-threads-runner")
              .has_value());
}

TEST_CASE("Differential.threadsT2sDivergenceShowsWasmtimesAnswer", "[threading]")
{
    // Wasmtime traps where the reference returns: the divergence names what Wasmtime answered.
    auto const text = std::string_view { R"((module
  (memory (export "mem") 1 4 shared)
  (func (export "agent") (param $id i32) (result i64 i64 i64 i64 i64)
    i64.const 0
    i64.const 0
    i64.const 0
    i64.const 0
    i64.const 0))
)" };
    auto program = isoline::fuzz::ThreadsModule { .shape = ThreadsShape::SingleAgent,
                                                  .agents = 1,
                                                  .text = std::string { text },
                                                  .bytes = compileThreadsText(text) };
    auto processes =
        isoline::differential::testing::RecordedRunner { wasmtimeTrapped("integer divide by zero") };
    auto files = isoline::differential::testing::NamedModuleFiles {};
    auto const oracle = WasmtimeOracle { "/tools/wasmtime", processes, files };
    auto const participants = threadsParticipants();
    auto const outcome = runThreadsProgram(laneOf(ThreadsLane::T2s),
                                           program,
                                           0,
                                           std::span { participants }.first(1),
                                           ThreadsOracles { .singleAgent = &oracle });
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().participant == "wasmtime");
    CHECK(outcome.error().actual == "trap 'integer divide by zero'");
}

TEST_CASE("Differential.threadsT2sToleratesWasmtimesWaitTrapOrder", "[threading]")
{
    // Out of bounds on an unshared memory, a wait traps ExpectedSharedMemory in Isoline and out of bounds in
    // Wasmtime (AtomicTrapOrder.hpp): T2s lets exactly that pair by, and still finds any other trap.
    auto const program = unsharedWaitOutOfBounds();
    auto const participants = threadsParticipants();
    auto const run = [&](std::string_view message) {
        auto processes = isoline::differential::testing::RecordedRunner { wasmtimeTrapped(message) };
        auto files = isoline::differential::testing::NamedModuleFiles {};
        auto const oracle = WasmtimeOracle { "/tools/wasmtime", processes, files };
        return runThreadsProgram(
            laneOf(ThreadsLane::T2s), program, 0, participants, ThreadsOracles { .singleAgent = &oracle });
    };
    CHECK(run("out of bounds memory access").has_value());
    auto const other = run("integer divide by zero");
    REQUIRE_FALSE(other.has_value());
    CHECK(other.error().participant == "wasmtime");

    // The same pair on a memory recorded as shared is not the documented order: it is a finding.
    auto shared = program;
    shared.sharing = isoline::binary::Sharing::Shared;
    auto processes =
        isoline::differential::testing::RecordedRunner { wasmtimeTrapped("out of bounds memory access") };
    auto files = isoline::differential::testing::NamedModuleFiles {};
    auto const oracle = WasmtimeOracle { "/tools/wasmtime", processes, files };
    CHECK_FALSE(
        runThreadsProgram(
            laneOf(ThreadsLane::T2s), shared, 0, participants, ThreadsOracles { .singleAgent = &oracle })
            .has_value());
}

TEST_CASE("Differential.threadsT2sUnsharedWaitOutOfBoundsMatchesWasmtime", "[threading]")
{
    // The same program on the Wasmtime ISOLINE_WASMTIME names: it really does check bounds first.
    auto const wasmtime = core::LiveEnvironment {}.get("ISOLINE_WASMTIME");
    if (!wasmtime || wasmtime->empty())
        SKIP("ISOLINE_WASMTIME is not set");
    auto const scratch = isoline::differential::testing::ScratchDirectory { std::filesystem::current_path()
                                                                            / "threads-t2s-wait-order" };
    auto processes = ProcessRunner { scratch.path() };
    auto files = DirectoryModuleFiles { scratch.path() / "modules" };
    auto const oracle = WasmtimeOracle { *wasmtime, processes, files };
    auto const participants = threadsParticipants();
    auto const outcome = runThreadsProgram(laneOf(ThreadsLane::T2s),
                                           unsharedWaitOutOfBounds(),
                                           0,
                                           participants,
                                           ThreadsOracles { .singleAgent = &oracle });
    INFO((outcome ? std::string {} : outcome.error().actual));
    CHECK(outcome.has_value());
}

namespace
{

/// A threads program of two agents that each do nothing but return zeros, its `nop` the line a test-only
/// engine rewrites (ThreadsParticipant::rewrite).
[[nodiscard]] isoline::fuzz::ThreadsModule idleAgents()
{
    auto const text = std::string_view { R"((module
  (import "env" "mem" (memory 1 4 shared))
  (func (export "agent") (param $id i32) (result i64 i64 i64 i64 i64)
    nop
    i64.const 0
    i64.const 0
    i64.const 0
    i64.const 0
    i64.const 0))
)" };
    return isoline::fuzz::ThreadsModule { .shape = ThreadsShape::RaceFree,
                                          .agents = 2,
                                          .text = std::string { text },
                                          .bytes = compileThreadsText(text) };
}

/// A test-only engine: the reference, but each agent first waits out a timeout of 500 ms on a cell no one
/// notifies, and drops what the wait returned. It computes what the reference does, every field T2 compares
/// alike, and spends half a second of the wall clock doing nothing: what a machine that starves the process
/// does to every engine's run.
[[nodiscard]] std::string stalledHalfASecond(std::string_view text)
{
    return replaceInstruction(
        text, "nop", "i32.const 0\ni32.const 0\ni64.const 500000000\nmemory.atomic.wait32\ndrop");
}

/// A test-only engine: the reference, but each agent first spins forever, spending CPU time.
[[nodiscard]] std::string spinsForever(std::string_view text)
{
    return replaceInstruction(text, "nop", "loop\nbr 0\nend");
}

/// The reference, and a test-only engine of it named @p name that rewrites the program by @p rewrite.
[[nodiscard]] std::array<ThreadsParticipant, 2> referenceAnd(std::string_view name,
                                                             std::string (*rewrite)(std::string_view text))
{
    auto const reference = threadsParticipants().front();
    return { reference,
             ThreadsParticipant { .name = name,
                                  .engine = reference.engine,
                                  .dispatch = reference.dispatch,
                                  .rewrite = rewrite } };
}

} // namespace

TEST_CASE("Differential.threadsRunMeetsTheCallersDeadline", "[threading]")
{
    // An agent that never wakes is RunFailure::Deadline by the caller's deadline, well before the default
    // one or a fuzzer's -timeout: the divergence names the engine that hung.
    auto const engines = referenceAnd("waits-forever", [](std::string_view original) {
        return replaceInstruction(
            original, "nop", "i32.const 0\ni32.const 0\ni64.const -1\nmemory.atomic.wait32\ndrop");
    });
    auto const started = std::chrono::steady_clock::now();
    auto const outcome = runThreadsProgram(laneOf(ThreadsLane::T2),
                                           idleAgents(),
                                           0,
                                           engines,
                                           {},
                                           { .deadline = std::chrono::milliseconds { 300 } });
    auto const elapsed = std::chrono::steady_clock::now() - started;
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().participant == "waits-forever");
    CHECK(outcome.error().field.ends_with("failure"));
    CHECK(outcome.error().actual == "a hang: past its wall-clock deadline");
    CHECK(elapsed < std::chrono::seconds { 5 });
}

TEST_CASE("Differential.threadsGuardCountsWorkNotWallTime", "[threading]")
{
    // P21b's campaign: under SCHED_IDLE, runs of a few milliseconds took up to 19 s on the wall clock, past
    // the fuzzer's 2 s deadline, so the guard cut one engine's agents off and the lane compared where (the
    // failure, or, both cut off, the memory). An engine whose agents stall half a second without working
    // stands for that machine: a guard of 300 ms of CPU time lets it end, and it agrees with the reference.
    using namespace std::chrono_literals;
    auto const engines = referenceAnd("stalled", &stalledHalfASecond);
    auto const started = std::chrono::steady_clock::now();
    auto const outcome = runThreadsProgram(
        laneOf(ThreadsLane::T2), idleAgents(), 0, engines, {}, { .budget = 300ms, .deadline = 30s });
    INFO((outcome ? std::string {} : outcome.error().field + ": " + outcome.error().actual));
    CHECK(outcome.has_value());
    CHECK(std::chrono::steady_clock::now() - started >= 500ms);
}

TEST_CASE("Differential.threadsGuardEndsASpinningRunOnItsBudget", "[threading]")
{
    // An engine whose agents spin forever spends CPU time: its budget ends the run long before the wall-clock
    // deadline, under the interleaving scheduler and on real threads alike, and the lane reports it hung.
    using namespace std::chrono_literals;
    auto const engines = referenceAnd("spins-forever", &spinsForever);
    for (auto const lane: { ThreadsLane::T1, ThreadsLane::T2 })
    {
        INFO(laneOf(lane).name);
        auto const started = std::chrono::steady_clock::now();
        auto const outcome = runThreadsProgram(
            laneOf(lane), idleAgents(), 0, engines, {}, { .budget = 300ms, .deadline = 30s });
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().participant == "spins-forever");
        CHECK(outcome.error().field == "failure");
        CHECK(outcome.error().actual == "a hang: past its CPU-time budget");
        CHECK(std::chrono::steady_clock::now() - started < 10s);
    }
}

TEST_CASE("Differential.threadsGuardedRunIsAHangNeverAComparison", "[threading]")
{
    // Where a guard cut the agents off is the machine's to decide, so nothing of such a run is compared: a
    // reference that hangs is reported hung itself, not as a divergence of the next engine in its failure,
    // and two runs that both hang are never compared by the memory they were cut off with.
    using namespace std::chrono_literals;
    auto const reference = threadsParticipants().front();
    auto const spinning = ThreadsParticipant { .name = "reference-spins-forever",
                                               .engine = reference.engine,
                                               .dispatch = reference.dispatch,
                                               .rewrite = &spinsForever };
    auto const spinningAgain = ThreadsParticipant { .name = "spins-forever",
                                                    .engine = reference.engine,
                                                    .dispatch = reference.dispatch,
                                                    .rewrite = &spinsForever };
    for (auto const& engines:
         { std::to_array({ spinning, reference }), std::to_array({ spinning, spinningAgain }) })
        for (auto const lane: { ThreadsLane::T1, ThreadsLane::T2 })
        {
            INFO(laneOf(lane).name << ", then " << engines.back().name);
            auto const outcome = runThreadsProgram(
                laneOf(lane), idleAgents(), 0, engines, {}, { .budget = 200ms, .deadline = 30s });
            REQUIRE_FALSE(outcome.has_value());
            CHECK(outcome.error().participant == "reference-spins-forever");
            CHECK(outcome.error().field == "failure");
            CHECK(outcome.error().actual.starts_with("a hang: "));
        }
}

TEST_CASE("Differential.threadsGuardEndingsAreNeverCompared")
{
    // Exactly the guards' endings are hangs: the programs' own endings, and the harness's, are compared.
    using isoline::differential::RunFailure;
    using isoline::differential::RunFailureRows;
    using isoline::differential::RunVerdict;
    for (auto const& row: RunFailureRows)
    {
        INFO(row.name);
        CHECK((row.verdict == RunVerdict::Hung)
              == (row.failure == RunFailure::Deadline || row.failure == RunFailure::Budget));
        // Only the budget's ending may be the machine's and is run again; the wall-clock deadline has all the
        // room libFuzzer's -timeout leaves already.
        CHECK((row.recovery == isoline::differential::OracleRecovery::Rerun)
              == (row.failure == RunFailure::Budget));
    }
}

TEST_CASE("Differential.threadsBudgetCountsTheAgentsOwnThreads", "[threading]")
{
    // P21b's campaign at nice 10 under load: runs of a few milliseconds spent "2 s of CPU time" in a process
    // whose budget counted every thread of it. The budget counts the run's agents' threads alone: another
    // thread of the process that works all through the run spends none of it.
    using namespace std::chrono_literals;
    auto const engines = referenceAnd("stalled", &stalledHalfASecond);
    auto const program = idleAgents();
    auto const threadsProgram =
        ThreadsProgram { .text = program.text, .bytes = program.bytes, .agents = program.agents };
    auto isDone = std::atomic<bool> { false };
    auto busy = std::thread { [&] {
        while (!isDone.load(std::memory_order_relaxed))
        {
        }
    } };
    auto const observed =
        observeThreads(engines.back(),
                       threadsProgram,
                       ThreadsRunConfig { .execution = ThreadsExecution::RealThreads,
                                          .mode = isoline::runtime::ExecutionMode::Production,
                                          .guard = { .budget = 200ms, .deadline = 30s } });
    isDone.store(true, std::memory_order_relaxed);
    busy.join();
    CHECK(observed.failure == isoline::differential::RunFailure::None);
}

namespace
{

/// A budget clock that jumps 10 s at each of its first @p stalls readings after the first, and stands still
/// after: a machine that charged an agent seconds of CPU time it did not work for, once or for good.
class StallingClock final: public core::IClock
{
  public:
    explicit StallingClock(uint64_t stalls) noexcept: _stalls { stalls } {}

    [[nodiscard]] core::SteadyTimePoint now() const noexcept override
    {
        using namespace std::chrono_literals;
        auto const reading = _readings.fetch_add(1, std::memory_order_relaxed);
        return core::SteadyTimePoint { std::chrono::duration_cast<core::SteadyDuration>(
            10s * static_cast<int64_t>(std::min(reading, _stalls))) };
    }

  private:
    uint64_t _stalls;
    mutable std::atomic<uint64_t> _readings { 0 };
};

} // namespace

TEST_CASE("Differential.threadsBudgetOverrunRunsOnceMore", "[threading]")
{
    // A run past its CPU-time budget runs once more with four times it, the reference's as any other's: a
    // stall the machine charged it once is no hang, and the rerun's answer is compared; one that strikes the
    // rerun too is that engine's hang.
    using namespace std::chrono_literals;
    auto const reference = threadsParticipants().front();
    auto const stalled = [&](std::string_view name) {
        return ThreadsParticipant { .name = name,
                                    .engine = reference.engine,
                                    .dispatch = reference.dispatch,
                                    .rewrite = &stalledHalfASecond };
    };
    auto const engines = std::to_array({ stalled("stalled-reference"), stalled("stalled") });
    auto const run = [&](StallingClock const& clock, ThreadsTally& tally) {
        auto const row = laneOf(ThreadsLane::T2);
        return isoline::fuzz::runThreadsProgram(row,
                                                idleAgents(),
                                                0,
                                                engines,
                                                {},
                                                { .budget = 300ms, .deadline = 30s, .budgetClock = &clock },
                                                &tally);
    };
    {
        auto const once = StallingClock { 1 };
        auto tally = ThreadsTally {};
        auto const outcome = run(once, tally);
        INFO((outcome ? std::string {} : outcome.error().participant + ": " + outcome.error().actual));
        CHECK(outcome.has_value());
        CHECK(tally.reruns.load() == 1);
    }
    {
        auto const forGood = StallingClock { std::numeric_limits<uint64_t>::max() };
        auto tally = ThreadsTally {};
        auto const outcome = run(forGood, tally);
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().participant == "stalled-reference");
        CHECK(outcome.error().actual == "a hang: past its CPU-time budget");
        CHECK(tally.reruns.load() == 1);
    }
}

TEST_CASE("Differential.threadsRunLeavesNoThreadBehind", "[threading]")
{
    // Every thread a run starts - the scheduler's, the agents', the budget's watch - has ended when
    // observeThreads() returns, in every execution and whether or not a guard ended the run: a thread that
    // outlived its input would run beside the next one. Counted where the platform lists a process's threads.
    using namespace std::chrono_literals;
    auto const tasks = std::filesystem::path { "/proc/self/task" };
    if (!std::filesystem::is_directory(tasks))
        SKIP("the platform lists no process's threads");
    // The process's threads, by their ids.
    auto const threadIds = [&] {
        auto ids = std::set<std::string> {};
        for (auto const& entry: std::filesystem::directory_iterator { tasks })
            ids.insert(entry.path().filename().string());
        return ids;
    };
    // The threads not among @p baseline, once the threads a run joined have left the list: a joined thread
    // leaves it a moment after its join returns, once the kernel has torn it down; a thread that outlived its
    // run would not leave it at all.
    auto const strangersTo = [&](std::set<std::string> const& baseline) {
        auto const end = std::chrono::steady_clock::now() + 2s;
        while (true)
        {
            auto const ids = threadIds();
            auto strangers = std::vector<std::string> {};
            std::ranges::set_difference(ids, baseline, std::back_inserter(strangers));
            if (strangers.empty() || std::chrono::steady_clock::now() >= end)
                return strangers;
            std::this_thread::sleep_for(1ms);
        }
    };
    auto const reference = threadsParticipants().front();
    auto const spinning = ThreadsParticipant { .name = "spins-forever",
                                               .engine = reference.engine,
                                               .dispatch = reference.dispatch,
                                               .rewrite = &spinsForever };
    auto const program = idleAgents();
    auto const threadsProgram =
        ThreadsProgram { .text = program.text, .bytes = program.bytes, .agents = program.agents };
    // Threads no run starts come and go beside the runs, so the runs are judged by which threads they leave,
    // not by how many there are: one an earlier test case joined may still be leaving the list, and a
    // sanitizer's runtime starts a thread of its own with the process's first (ThreadSanitizer's background
    // thread), in this case's first run if no case before it started one. A thread started and joined here
    // starts it before the baseline is taken.
    std::thread { [] {} }.join();
    auto const baseline = threadIds();
    for (auto const& participant: { reference, spinning })
        for (auto const execution: { ThreadsExecution::Interleaved, ThreadsExecution::RealThreads })
        {
            INFO(participant.name << (execution == ThreadsExecution::Interleaved ? ", interleaved"
                                                                                 : ", real threads"));
            auto const observed = observeThreads(
                participant,
                threadsProgram,
                ThreadsRunConfig { .execution = execution, .guard = { .budget = 100ms, .deadline = 30s } });
            CHECK(observed.failure
                  == (participant.rewrite == nullptr ? isoline::differential::RunFailure::None
                                                     : isoline::differential::RunFailure::Budget));
            CHECK(strangersTo(baseline).empty());
        }
}

TEST_CASE("Differential.threadsRunTimesItsAgents", "[threading]")
{
    // On real threads the observation carries the agents' wall clock, from their release to the last one's
    // end, which isoline-threads-runner reports as the benchmarks' time; an agent waiting out a 20 ms timeout
    // spans at least that. The setup before the release is not in it: each agent's instantiation runs a start
    // function that waits out 300 ms, which a clock started before the instantiations would count. The
    // interleaving scheduler's run is no time anyone measures: zero.
    using namespace std::chrono_literals;
    auto const agent = std::string_view { R"(
  (func (export "agent") (param $id i32) (result i64 i64 i64 i64 i64)
    i32.const 0
    i32.const 0
    i64.const 20000000
    memory.atomic.wait32
    drop
    i64.const 0
    i64.const 0
    i64.const 0
    i64.const 0
    i64.const 0))
)" };
    auto const memory = std::string { R"((module
  (import "env" "mem" (memory 1 4 shared)))" };
    auto const delayed = memory + R"(
  (func $setup
    i32.const 0
    i32.const 0
    i64.const 300000000
    memory.atomic.wait32
    drop)
  (start $setup))" + std::string { agent };
    auto const bytes = compileThreadsText(delayed);
    auto const program = ThreadsProgram { .text = delayed, .bytes = bytes, .agents = 2 };
    auto const reference = threadsParticipants().front();
    auto const started = std::chrono::steady_clock::now();
    auto const real =
        observeThreads(reference,
                       program,
                       ThreadsRunConfig { .execution = ThreadsExecution::RealThreads,
                                          .mode = isoline::runtime::ExecutionMode::Production });
    auto const elapsed = std::chrono::steady_clock::now() - started;
    REQUIRE(real.failure == isoline::differential::RunFailure::None);
    REQUIRE(elapsed >= 600ms + 20ms);
    CHECK(real.agentsWallClock >= 20ms);
    CHECK(real.agentsWallClock < 300ms);
    auto const plain = memory + std::string { agent };
    auto const plainBytes = compileThreadsText(plain);
    auto const interleaved =
        observeThreads(reference,
                       ThreadsProgram { .text = plain, .bytes = plainBytes, .agents = 2 },
                       ThreadsRunConfig { .execution = ThreadsExecution::Interleaved });
    REQUIRE(interleaved.failure == isoline::differential::RunFailure::None);
    CHECK(interleaved.agentsWallClock == std::chrono::nanoseconds { 0 });
}

TEST_CASE("Differential.wasmtimeIsKilledBelowTheFuzzerTimeout", "[threading]")
{
    // Both Wasmtime participants of the threads fuzzer, killed on the run and on its rerun: each run's CPU
    // budget is the deadline plus the grace (four times it on the rerun), and the wall time each may take is
    // the backstop the fuzzer's process runner applies, ThreadsWasmtimeBackstop on both, so that a blocked
    // wasmtime and its rerun end before libFuzzer's -timeout fires; the threads runner is told its deadline,
    // which it enforces itself.
    using namespace std::chrono_literals;
    using isoline::differential::killRuleFor;
    using isoline::differential::ProcessError;
    using isoline::differential::ProcessErrorKind;
    using isoline::differential::testing::NamedModuleFiles;
    using isoline::differential::testing::RecordedRunner;
    using isoline::fuzz::ThreadsWasmtimeBackstop;
    using isoline::fuzz::ThreadsWasmtimeGrace;
    using isoline::fuzz::ThreadsWasmtimeKillPolicy;
    using isoline::fuzz::ThreadsWasmtimeTimeout;
    auto const killed =
        std::unexpected { ProcessError { .kind = ProcessErrorKind::TimedOut, .detail = "killed" } };
    auto const firstBudget = std::chrono::milliseconds { ThreadsWasmtimeTimeout + ThreadsWasmtimeGrace };
    auto const rerunBudget = firstBudget * isoline::differential::OracleRerunDeadlineScale;

    // The fuzzer's own runner, built where the fuzzer builds it, carries the policy the checks below assume.
    CHECK(isoline::fuzz::makeThreadsWasmtimeRunner(std::filesystem::temp_directory_path()).killPolicy()
          == ThreadsWasmtimeKillPolicy);
    auto const checkKills = [&](RecordedRunner const& processes) {
        REQUIRE(processes.timeouts().size() == 2);
        CHECK(processes.timeouts()[0] == firstBudget);
        CHECK(processes.timeouts()[1] == rerunBudget);
        for (auto const timeout: processes.timeouts())
        {
            auto const rule = killRuleFor(timeout, ThreadsWasmtimeKillPolicy);
            CHECK(rule.cpuBudget == timeout);
            CHECK(rule.wallBackstop == ThreadsWasmtimeBackstop);
        }
    };
    CHECK(firstBudget == 5s);
    CHECK(killRuleFor(firstBudget, ThreadsWasmtimeKillPolicy).wallBackstop
              + killRuleFor(rerunBudget, ThreadsWasmtimeKillPolicy).wallBackstop
          < isoline::fuzz::fuzzToolRow(isoline::fuzz::FuzzTool::ThreadsFuzzer).libFuzzerTimeout);

    auto files = NamedModuleFiles {};
    auto oracleProcesses = RecordedRunner { killed };
    auto const oracle =
        WasmtimeOracle { "wasmtime", oracleProcesses, files, ThreadsWasmtimeTimeout, ThreadsWasmtimeGrace };
    auto const arguments = std::to_array<isoline::runtime::Value>({ isoline::runtime::I32 { 0 } });
    auto const singleAgent = isoline::fuzz::generateThreadsModule({}, ThreadsShape::SingleAgent);
    [[maybe_unused]] auto const called = oracle.call(singleAgent.bytes, "agent", arguments);
    CHECK(oracleProcesses.program() == "wasmtime");
    checkKills(oracleProcesses);

    auto runnerProcesses = RecordedRunner { killed };
    auto const client = WasmtimeThreadsRunner {
        "wasmtime-threads-runner", runnerProcesses, files, ThreadsWasmtimeTimeout, ThreadsWasmtimeGrace
    };
    auto const program = isoline::fuzz::generateThreadsModule({}, ThreadsShape::RaceFree);
    [[maybe_unused]] auto const ran =
        client.run({ .text = program.text, .bytes = program.bytes, .agents = program.agents }, 7);
    checkKills(runnerProcesses);
    REQUIRE(runnerProcesses.arguments().size() == 4);
    CHECK(runnerProcesses.arguments()[2] == "7");
    CHECK(runnerProcesses.arguments()[3] == "2000");
}

TEST_CASE("Differential.threadsRunnerDeadlineIsToleratedAndAnOverrunTwiceIsAFinding", "[threading]")
{
    // The runner's own deadline leaves the program uncompared, as T2s tolerates Wasmtime's timeout; a kill
    // past its grace on the run and on its rerun (a hang), a crash, a failure and malformed output are
    // findings.
    using isoline::differential::OracleFault;
    using isoline::differential::ProcessError;
    using isoline::differential::ProcessErrorKind;
    using isoline::differential::ProcessResult;
    using isoline::differential::ThreadsRunnerErrorKind;
    using isoline::differential::testing::NamedModuleFiles;
    using isoline::differential::testing::RecordedRunner;
    struct Case
    {
        std::expected<ProcessResult, ProcessError> recorded;
        ThreadsRunnerErrorKind kind;
        OracleFault fault;
    };
    auto const cases = std::to_array<Case>({
        { ProcessResult { .exitCode = isoline::differential::ThreadsRunnerDeadlineExit,
                          .standardOutput = {},
                          .standardError = {} },
          ThreadsRunnerErrorKind::Deadline,
          OracleFault::Tolerated },
        { std::unexpected { ProcessError { .kind = ProcessErrorKind::TimedOut, .detail = "killed" } },
          ThreadsRunnerErrorKind::Overran,
          OracleFault::HarnessFault },
        { std::unexpected { ProcessError { .kind = ProcessErrorKind::Killed, .detail = "SIGSEGV" } },
          ThreadsRunnerErrorKind::Process,
          OracleFault::HarnessFault },
        { ProcessResult { .exitCode = 1, .standardOutput = {}, .standardError = {} },
          ThreadsRunnerErrorKind::Failed,
          OracleFault::HarnessFault },
        { ProcessResult { .exitCode = 0, .standardOutput = "agent 0 sleeps\n", .standardError = {} },
          ThreadsRunnerErrorKind::Unparsed,
          OracleFault::HarnessFault },
    });
    auto const program = isoline::fuzz::generateThreadsModule({}, ThreadsShape::RaceFree);
    auto const reference = threadsParticipants();
    auto const& lane = ThreadsLanes[std::to_underlying(ThreadsLane::T2)];
    for (auto const& testCase: cases)
    {
        INFO(std::to_underlying(testCase.kind));
        auto files = NamedModuleFiles {};
        auto processes = RecordedRunner { testCase.recorded };
        auto const client = WasmtimeThreadsRunner { "wasmtime-threads-runner", processes, files };
        auto const answer =
            client.run({ .text = program.text, .bytes = program.bytes, .agents = program.agents }, 0);
        REQUIRE_FALSE(answer.has_value());
        CHECK(answer.error().kind == testCase.kind);
        CHECK(answer.error().fault() == testCase.fault);
        auto const outcome = runThreadsProgram(
            lane, program, 0, std::span { reference }.first(1), ThreadsOracles { .agents = &client });
        CHECK(outcome.has_value() == (testCase.fault == OracleFault::Tolerated));
        if (!outcome)
            CHECK(outcome.error().field == "runner");
    }
}

TEST_CASE("Differential.threadsT2sRerunsAWasmtimeKilledPastItsGrace", "[threading]")
{
    // Fuzz run 48090305166: guests Wasmtime runs in milliseconds, killed past its timeout and grace because
    // the machine stalled. The oracle runs such a call once more, and T2s compares that run's answer as any
    // other; killed on both runs, or crashed, or not started, Wasmtime is a finding.
    using isoline::differential::ProcessError;
    using isoline::differential::ProcessErrorKind;
    using isoline::differential::ProcessResult;
    using isoline::differential::testing::NamedModuleFiles;
    using isoline::differential::testing::RecordedRunner;
    using Recorded = std::expected<ProcessResult, ProcessError>;
    auto const ended = [](ProcessErrorKind kind) {
        return Recorded { std::unexpected { ProcessError { .kind = kind, .detail = "ended" } } };
    };
    auto const program = unsharedWaitOutOfBounds();
    auto const participants = threadsParticipants();
    auto const run = [&](std::vector<Recorded> recorded) {
        auto processes = RecordedRunner { std::move(recorded) };
        auto files = NamedModuleFiles {};
        auto const oracle = WasmtimeOracle { "/tools/wasmtime", processes, files };
        return runThreadsProgram(
            laneOf(ThreadsLane::T2s), program, 0, participants, ThreadsOracles { .singleAgent = &oracle });
    };
    auto const killed = ended(ProcessErrorKind::TimedOut);
    CHECK(run({ killed, wasmtimeTrapped("out of bounds memory access") }).has_value());

    auto const diverged = run({ killed, wasmtimeTrapped("integer divide by zero") });
    REQUIRE_FALSE(diverged.has_value());
    CHECK(diverged.error().field == "agent 0 outcome");

    for (auto const kind:
         { ProcessErrorKind::TimedOut, ProcessErrorKind::NotStarted, ProcessErrorKind::Killed })
    {
        INFO(std::to_underlying(kind));
        auto const outcome = run({ ended(kind) });
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().participant == "wasmtime");
        CHECK(outcome.error().field == "oracle");
    }
}

TEST_CASE("Differential.threadsRunnerRerunsAnOverrunAndComparesTheRerun", "[threading]")
{
    // A runner killed past its deadline and grace on a stalled machine runs once more, with four times them,
    // and T2 compares that run's answer as any other: the reference's own answer passes, a changed one is a
    // divergence of the runner's values, not of the runner.
    using namespace std::chrono_literals;
    using isoline::differential::ProcessError;
    using isoline::differential::ProcessErrorKind;
    using isoline::differential::ProcessResult;
    using isoline::differential::testing::NamedModuleFiles;
    using isoline::differential::testing::RecordedRunner;
    using Recorded = std::expected<ProcessResult, ProcessError>;
    auto const program = isoline::fuzz::generateThreadsModule({}, ThreadsShape::RaceFree);
    auto const reference = threadsParticipants();
    auto const& lane = laneOf(ThreadsLane::T2);
    auto const threadsProgram = isoline::differential::ThreadsProgram { .text = program.text,
                                                                        .bytes = program.bytes,
                                                                        .agents = program.agents };
    auto const observed = observeThreads(
        reference.front(),
        threadsProgram,
        { .execution = lane.execution, .mode = lane.mode, .seed = 0, .guard = { .deadline = 2s } });
    // The runner's protocol (WasmtimeThreadsRunner.hpp) of the reference's answer, its memory digest offset
    // by
    // @p skew.
    auto const answerOf = [&observed](uint64_t skew) {
        auto output = std::string {};
        for (auto const index: std::views::iota(std::size_t { 0 }, observed.agents.size()))
        {
            REQUIRE_FALSE(observed.agents[index].trap.has_value());
            output += std::format("agent {} ok", index);
            for (auto const result: observed.agents[index].results)
                output += std::format(" {}", result);
            output += '\n';
        }
        output += std::format("memory {} {}\n", observed.memoryPages, observed.memoryDigest + skew);
        return Recorded { ProcessResult { .exitCode = 0, .standardOutput = output, .standardError = {} } };
    };
    auto const killed = Recorded { std::unexpected {
        ProcessError { .kind = ProcessErrorKind::TimedOut, .detail = "killed" } } };
    auto const run = [&](Recorded rerun) {
        auto processes = RecordedRunner { { killed, std::move(rerun) } };
        auto files = NamedModuleFiles {};
        auto const client = WasmtimeThreadsRunner { "wasmtime-threads-runner", processes, files, 2s, 3s };
        auto outcome = runThreadsProgram(
            lane, program, 0, std::span { reference }.first(1), ThreadsOracles { .agents = &client });
        CHECK(client.reruns() == 1);
        CHECK(processes.timeouts() == std::vector<std::chrono::milliseconds> { 5s, 20s });
        return outcome;
    };
    CHECK(run(answerOf(0)).has_value());
    auto const diverged = run(answerOf(1));
    REQUIRE_FALSE(diverged.has_value());
    CHECK(diverged.error().participant == "wasmtime-threads-runner");
    CHECK(diverged.error().field != "runner");
}

TEST_CASE("Differential.threadsRunnerEnforcesItsDeadline", "[threading]")
{
    // A program that never ends, run by the stand-in with a short deadline: the runner interrupts it itself
    // and says so, well before the process is killed.
    auto const standIn = core::LiveEnvironment {}.get("ISOLINE_THREADS_RUNNER_STANDIN");
    if (!standIn || standIn->empty())
        SKIP("ISOLINE_THREADS_RUNNER_STANDIN is not set (ctest sets it)");
    using namespace std::chrono_literals;
    auto const scratch = isoline::differential::testing::ScratchDirectory { std::filesystem::current_path()
                                                                            / "threads-runner-deadline" };
    auto processes = ProcessRunner { scratch.path() };
    auto files = DirectoryModuleFiles { scratch.path() / "modules" };
    auto const client = WasmtimeThreadsRunner { *standIn, processes, files, 200ms, 60s };
    auto const text = std::string_view { R"((module
  (import "env" "mem" (memory 1 4 shared))
  (func (export "agent") (param $id i32) (result i64 i64 i64 i64 i64)
    loop $forever
      br $forever
    end
    unreachable))
)" };
    auto const bytes = compileThreadsText(text);
    auto const answer = client.run({ .text = text, .bytes = bytes, .agents = 2 }, 0);
    REQUIRE_FALSE(answer.has_value());
    CHECK(answer.error().kind == isoline::differential::ThreadsRunnerErrorKind::Deadline);
}
