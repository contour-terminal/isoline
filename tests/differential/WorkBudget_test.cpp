// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "DifferentialRunner.hpp"
#include "Observation.hpp"
#include "WorkBudget.hpp"
#include <isoline/binary/Opcode.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using namespace isoline;
using namespace isoline::differential;

namespace
{

/// The binary of a module given as text.
[[nodiscard]] std::vector<std::byte> compiled(std::string_view text)
{
    auto module = text::compileText(text, text::TextLimits {});
    REQUIRE(module.has_value());
    return std::move(*module);
}

/// A module of @p exports exported functions, each a tail-call loop of a 20-instruction body.
[[nodiscard]] std::vector<std::byte> tailCallLoops(int exports)
{
    auto text = std::string { "(module" };
    for (auto const index: std::views::iota(0, exports))
    {
        text += std::format(" (func (export \"f{}\")", index);
        for ([[maybe_unused]] auto const repeat: std::views::iota(0, 9))
            text += " (drop (i32.const 1))";
        text += std::format(" (return_call {}))", index);
    }
    return compiled(text + ")");
}

/// The instructions the calls of one lane may run at the most under @p limits: each call its steps times the
/// longest body, for every call of every participant in every observation mode.
[[nodiscard]] uint64_t laneWork(std::span<std::byte const> module,
                                runtime::StoreLimits const& limits,
                                std::size_t participants)
{
    auto const loaded = loadForComparison(module);
    REQUIRE(loaded.has_value());
    auto longest = std::size_t { 1 };
    for (auto const& function: (*loaded)->module().code)
        longest = std::max(longest, function.body.size());
    auto const calls = ((*loaded)->module().exports.size() * DifferentialRunner::CallRounds) + 2;
    return limits.maxSteps * longest * calls * participants * ObservationModeCount;
}

/// laneWork() of two modules linked in one store: a call may run in the longest body of either all along.
[[nodiscard]] uint64_t linkedWork(std::span<LoadedModule const> modules,
                                  runtime::StoreLimits const& limits,
                                  std::size_t participants)
{
    auto longest = std::size_t { 1 };
    auto exports = std::size_t { 0 };
    for (auto const& linked: modules)
    {
        exports += linked.module->module().exports.size();
        for (auto const& function: linked.module->module().code)
            longest = std::max(longest, function.body.size());
    }
    auto const calls = (exports * DifferentialRunner::CallRounds) + modules.size() + 1;
    return limits.maxSteps * longest * calls * participants * ObservationModeCount;
}

/// @p count participants of the first one's relaxed choices, to which a runner adds none.
[[nodiscard]] std::vector<Participant> alike(std::size_t count)
{
    return std::vector<Participant>(count, referenceParticipant());
}

/// The reference at the deterministic profile, then one participant at each of @p choices.
[[nodiscard]] std::vector<Participant> referenceAnd(std::span<numerics::RelaxedChoicePolicy const> choices)
{
    auto participants = alike(1);
    for (auto const& relaxed: choices)
        participants.push_back(referenceParticipant(relaxed));
    return participants;
}

/// Two choice sets that differ from the deterministic profile and from each other.
constexpr auto ChoiceA = numerics::RelaxedChoicePolicy::wasmtimeDeterministic();
constexpr auto ChoiceB = ChoiceA.with(binary::Opcode::I8x16RelaxedSwizzle, 1);

} // namespace

TEST_CASE("Differential.everyBuildHasACost")
{
    // Every ISOLINE_SANITIZE value has a row, and none is faster than the plain build: the build of this test
    // found its own (WorkBudget.cpp's static_assert).
    for (auto const sanitizer: std::to_array<std::string_view>({ "", "address", "thread" }))
    {
        INFO(sanitizer);
        auto const row = std::ranges::find(BuildCosts, sanitizer, &BuildCostRow::sanitizer);
        REQUIRE(row != BuildCosts.end());
        CHECK(row->slowdown >= 1);
        CHECK(!row->reason.empty());
    }
    CHECK(std::ranges::find(BuildCosts, thisBuild().sanitizer, &BuildCostRow::sanitizer) != BuildCosts.end());
    STATIC_CHECK(laneInstructionBudget(1) > laneInstructionBudget(8));
}

TEST_CASE("Differential.sizesALanesWorkFromTheTimeout")
{
    // An endless tail-call loop of 20 instructions per step (the fuzz smoke's timeout,
    // tests/fuzz/regressions/differential/timeout-global-get-tail-call-loop.bin) ran FuzzLimits' 100'000
    // steps per call: 7 s under ASan on a workstation, past the 10 s timeout on CI. Its steps now share the
    // lane's budget among every call of every participant in every mode, whatever the build and the exports.
    constexpr auto Participants = std::size_t { 4 };
    for (auto const& build: BuildCosts)
    {
        for (auto const exports: { 1, 8 })
        {
            INFO(build.sanitizer << ", " << exports << " exports");
            auto const module = tailCallLoops(exports);
            auto const limits = laneLimitsFor(module, alike(Participants), build.slowdown);
            CHECK(limits.maxSteps < FuzzLimits.maxSteps);
            CHECK(limits.maxSteps <= fuzzLimitsFor(module).maxSteps);
            CHECK(laneWork(module, limits, Participants) <= laneInstructionBudget(build.slowdown));
            // Within a step of the budget: the work is sized, not merely cut.
            auto const more = runtime::StoreLimits { .maxSteps = limits.maxSteps + 1 };
            CHECK(laneWork(module, more, Participants) > laneInstructionBudget(build.slowdown));
            // The other limits are FuzzLimits'.
            CHECK(limits.maxCallDepth == FuzzLimits.maxCallDepth);
        }
    }
    // More participants or a slower build get fewer steps.
    auto const module = tailCallLoops(1);
    CHECK(laneLimitsFor(module, alike(8), 1).maxSteps < laneLimitsFor(module, alike(4), 1).maxSteps);
    CHECK(laneLimitsFor(module, alike(4), 8).maxSteps < laneLimitsFor(module, alike(4), 1).maxSteps);
}

TEST_CASE("Differential.countsTheReferencesTheRunnerAdds")
{
    // The runner adds its first participant once at each relaxed choices another computes and it does not:
    // the limits are those of as many participants as run, not as many as are given.
    struct Row
    {
        std::vector<numerics::RelaxedChoicePolicy> choices; ///< Of the participants beside the reference.
        std::size_t added;                                  ///< The references the runner adds for them.
    };
    auto const deterministic = numerics::RelaxedChoicePolicy::deterministic();
    auto const module = tailCallLoops(1);
    for (auto const& row: std::to_array<Row>({
             { .choices = {}, .added = 0 },
             { .choices = { deterministic }, .added = 0 },
             { .choices = { ChoiceA }, .added = 1 },
             { .choices = { ChoiceA, deterministic, ChoiceA }, .added = 1 },
             { .choices = { ChoiceA, ChoiceB, ChoiceA }, .added = 2 },
         }))
    {
        INFO(row.choices.size() << " beside the reference, " << row.added << " added");
        auto const participants = referenceAnd(row.choices);
        auto const runs = participants.size() + row.added;
        CHECK(laneLimitsFor(module, participants, 1).maxSteps
              == laneLimitsFor(module, alike(runs), 1).maxSteps);
    }
}

TEST_CASE("Differential.runsALaneWithinItsBudget")
{
    // What the runner observes, the references it adds included, fits the budget its limits were sized from.
    auto const module = tailCallLoops(1);
    auto const seed = seedBytes(1);
    auto const checkRunner = [&](DifferentialRunner const& runner) {
        auto const observations = runner.observe(module, seed);
        REQUIRE(observations.has_value());
        auto const ran = static_cast<std::size_t>(
            std::ranges::count(*observations, ObservationMode::Unobserved, &ParticipantObservation::mode));
        CHECK(laneWork(module, runner.limits(), ran) <= laneInstructionBudget(thisBuild().slowdown));
        return ran;
    };
    auto const participants = referenceAnd(std::to_array({ ChoiceA, ChoiceB }));
    CHECK(checkRunner(DifferentialRunner { participants,
                                           Lane::Production,
                                           laneLimitsFor(module, participants, thisBuild().slowdown),
                                           InterruptionPlan {} })
          == participants.size() + 2);
    for (auto const lane: EveryLane)
    {
        INFO("lane " << unsigned { std::to_underlying(lane) });
        checkRunner(replayRunner(module, lane, EngineSet::Explicit, InterruptionPlan {}));
    }
}

TEST_CASE("Differential.keepsAStepAndFuzzLimitsOutsideTheBudget")
{
    // A call keeps a step however slow the build, and a module the harness does not compare,
    // or whose budget is above fuzzLimitsFor()'s, gets fuzzLimitsFor()'s.
    CHECK(laneLimitsFor(tailCallLoops(1), alike(1), 1'000'000'000).maxSteps == 1);
    auto const garbage = std::to_array<std::byte>({ std::byte { 0xFF } });
    CHECK(laneLimitsFor(garbage, alike(4), 8).maxSteps == FuzzLimits.maxSteps);
    auto const small = compiled(R"((module (func (export "f") (result i32) (i32.const 1))))");
    CHECK(laneLimitsFor(small, alike(2), 1).maxSteps == fuzzLimitsFor(small).maxSteps);
}

TEST_CASE("Differential.sizesALinkedRunFromEveryModule")
{
    // The steps of a linked run count the exports and the instantiation of every module, and the longest body
    // of any, whichever module has it: a call may run in either.
    constexpr auto Participants = std::size_t { 4 };
    auto const small = compiled(R"((module (func (export "f") (result i32) (i32.const 1))))");
    auto const large = tailCallLoops(8);
    auto const run = [](std::vector<std::byte> const& first, std::vector<std::byte> const& second) {
        auto loaded = loadForComparison(std::array { LinkedModule { .name = "provider", .bytes = first },
                                                     LinkedModule { .name = "consumer", .bytes = second } });
        REQUIRE(loaded.has_value());
        return std::move(*loaded);
    };
    for (auto const& build: BuildCosts)
    {
        INFO(build.sanitizer);
        auto const budget = laneInstructionBudget(build.slowdown);
        for (auto const& modules: { run(small, large), run(large, small), run(large, large) })
        {
            auto const limits = laneLimitsFor(modules, alike(Participants), build.slowdown);
            CHECK(linkedWork(modules, limits, Participants) <= budget);
            auto const more = runtime::StoreLimits { .maxSteps = limits.maxSteps + 1 };
            CHECK(linkedWork(modules, more, Participants) > budget);
            // Less than either gets alone, and nothing but the steps is cut.
            CHECK(limits.maxSteps < laneLimitsFor(large, alike(Participants), build.slowdown).maxSteps);
            CHECK(limits.maxCallDepth == FuzzLimits.maxCallDepth);
        }
    }
    // A run of one is the module alone.
    auto const alone = loadForComparison(std::array { LinkedModule { .name = {}, .bytes = large } });
    REQUIRE(alone.has_value());
    CHECK(laneLimitsFor(*alone, alike(4), 8).maxSteps == laneLimitsFor(large, alike(4), 8).maxSteps);
    // A throw in either cuts the steps of both.
    auto const throwing = compiled(R"((module (tag $t) (func (export "f") (throw $t))))");
    CHECK(laneLimitsFor(run(throwing, small), alike(1), 1).maxSteps == ThrowingModuleSteps);
    CHECK(laneLimitsFor(run(small, throwing), alike(1), 1).maxSteps == ThrowingModuleSteps);
}
