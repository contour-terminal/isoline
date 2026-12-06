// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "FuzzTargets.hpp"
#include "ThreadsGenerator.hpp"
#include "testing/ThreadsCorpus.hpp"
#include <ThreadsObservation.hpp>
#include <ThreadsRunner.hpp>
#include <isoline/api/Engine.hpp>

using isoline::differential::compareThreads;
using isoline::differential::observeThreads;
using isoline::differential::RunFailure;
using isoline::differential::scheduleIndependentFields;
using isoline::differential::ThreadsExecution;
using isoline::differential::ThreadsObservation;
using isoline::differential::threadsParticipants;
using isoline::differential::ThreadsProgram;
using isoline::differential::ThreadsRunConfig;
using isoline::fuzz::generateThreadsModule;
using isoline::fuzz::LastThreadsShape;
using isoline::fuzz::splitDifferentialInput;
using isoline::fuzz::ThreadsModule;
using isoline::fuzz::ThreadsShape;
using isoline::fuzz::testing::threadsCorpusInput;

namespace
{

/// The program corpus input @p index generates in @p shape.
[[nodiscard]] ThreadsModule programOf(uint64_t index, ThreadsShape shape)
{
    auto const input = threadsCorpusInput(index);
    return generateThreadsModule(splitDifferentialInput(input).moduleEntropy, shape);
}

/// The lines of @p text, each without its indentation.
[[nodiscard]] std::vector<std::string_view> instructionsOf(std::string_view text)
{
    auto lines = std::vector<std::string_view> {};
    for (auto const range: std::views::split(text, '\n'))
    {
        auto line = std::string_view { range.begin(), range.end() };
        line.remove_prefix(std::min(line.find_first_not_of(' '), line.size()));
        lines.push_back(line);
    }
    return lines;
}

} // namespace

TEST_CASE("ModuleGenerator.threadsShapesLoad", "[threading]")
{
    // Every shape's programs validate and load on the reference engine, and their agent counts are the
    // shape's.
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {
        .features = isoline::fuzz::ThreadsGeneratorFeatures,
        .engine = isoline::runtime::ExecutionEngine::Reference } };
    for (auto const shapeIndex: std::views::iota(0U, std::to_underlying(LastThreadsShape) + 1U))
    {
        auto const shape = static_cast<ThreadsShape>(shapeIndex);
        for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 100 }))
        {
            auto const program = programOf(index, shape);
            INFO(program.text);
            CHECK(engine.load(program.bytes).has_value());
            CHECK(program.agents >= 1);
            CHECK((shape == ThreadsShape::SingleAgent) == (program.agents == 1));
        }
    }
    // An empty entropy builds an agent of no statement.
    CHECK(generateThreadsModule({}, ThreadsShape::Interleaved).agents == 2);
}

TEST_CASE("ModuleGenerator.raceFreeBarriersWaitForever", "[threading]")
{
    // Every wait a RaceFree program makes is a barrier's, with timeout -1: no barrier's result depends on how
    // long an agent takes (D10). And the programs do have barriers.
    auto barriers = 0;
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 300 }))
    {
        auto const program = programOf(index, ThreadsShape::RaceFree);
        auto const lines = instructionsOf(program.text);
        for (auto const line: std::views::iota(std::size_t { 1 }, lines.size()))
            if (lines[line].starts_with("memory.atomic.wait"))
            {
                INFO(program.text);
                CHECK(lines[line - 1] == "i64.const -1");
                ++barriers;
            }
        // No other schedule-dependent instruction is left in it but the barriers' own notify and load.
        for (auto const line: lines)
            CHECK_FALSE(line.contains("cmpxchg"));
    }
    CHECK(barriers > 100);
}

TEST_CASE("ModuleGenerator.raceFreeModeIsScheduleIndependent", "[threading]")
{
    // Fifty RaceFree programs on the reference engine, each under 100 seeds of the interleaving scheduler:
    // one outcome in the fields lane T2 compares, whatever the schedule.
    auto const reference = threadsParticipants().front();
    auto differences = 0;
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 50 }))
    {
        auto const program = programOf(index, ThreadsShape::RaceFree);
        auto const run =
            ThreadsProgram { .text = program.text, .bytes = program.bytes, .agents = program.agents };
        auto first = std::optional<ThreadsObservation> {};
        for (auto const seed: std::views::iota(uint64_t { 0 }, uint64_t { 100 }))
        {
            auto observation =
                observeThreads(reference,
                               run,
                               ThreadsRunConfig { .execution = ThreadsExecution::Interleaved, .seed = seed });
            INFO(program.text);
            REQUIRE(observation.failure == RunFailure::None);
            for (auto const& agent: observation.agents)
                CHECK_FALSE(agent.trap.has_value());
            if (!first)
            {
                first = std::move(observation);
                continue;
            }
            auto const divergence = compareThreads(*first, observation, scheduleIndependentFields(), "seed");
            CHECK_FALSE(divergence.has_value());
            // The schedule does change what T2 leaves out: the seeds explore.
            if (compareThreads(*first, observation, isoline::differential::everyThreadsField(), "seed"))
                ++differences;
        }
    }
    CHECK(differences > 0);
}

TEST_CASE("ModuleGenerator.singleAgentMemoryIsSometimesUnshared", "[threading]")
{
    // A SingleAgent program defines its memory, shared or now and then not, so that the unshared kernels are
    // fuzzed too; every other shape's memory is imported by several stores and so always shared.
    auto const isShared = [](ThreadsModule const& program) {
        return std::ranges::any_of(instructionsOf(program.text), [](std::string_view line) {
            return (line.starts_with("(memory") || line.starts_with("(import")) && line.contains(" shared)");
        });
    };
    for (auto const shapeIndex: std::views::iota(0U, std::to_underlying(LastThreadsShape) + 1U))
    {
        auto const shape = static_cast<ThreadsShape>(shapeIndex);
        auto shared = 0;
        auto unshared = 0;
        for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 200 }))
        {
            auto const program = programOf(index, shape);
            CHECK(isShared(program) == (program.sharing == isoline::binary::Sharing::Shared));
            if (isShared(program))
                ++shared;
            else
                ++unshared;
        }
        INFO("shape " << shapeIndex);
        CHECK(shared > 0);
        CHECK((unshared > 0) == (shape == ThreadsShape::SingleAgent));
    }
}
