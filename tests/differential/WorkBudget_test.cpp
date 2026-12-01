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
            auto const limits = laneLimitsFor(module, Participants, build.slowdown);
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
    CHECK(laneLimitsFor(module, 8, 1).maxSteps < laneLimitsFor(module, 4, 1).maxSteps);
    CHECK(laneLimitsFor(module, 4, 8).maxSteps < laneLimitsFor(module, 4, 1).maxSteps);
}

TEST_CASE("Differential.keepsAStepAndFuzzLimitsOutsideTheBudget")
{
    // A call keeps a step however many calls share the budget, and a module the harness does not compare,
    // or whose budget is above fuzzLimitsFor()'s, gets fuzzLimitsFor()'s.
    CHECK(laneLimitsFor(tailCallLoops(1), 1'000'000'000, 1).maxSteps == 1);
    auto const garbage = std::to_array<std::byte>({ std::byte { 0xFF } });
    CHECK(laneLimitsFor(garbage, 4, 8).maxSteps == FuzzLimits.maxSteps);
    auto const small = compiled(R"((module (func (export "f") (result i32) (i32.const 1))))");
    CHECK(laneLimitsFor(small, 2, 1).maxSteps == fuzzLimitsFor(small).maxSteps);
}
