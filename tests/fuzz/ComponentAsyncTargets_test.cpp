// SPDX-License-Identifier: Apache-2.0
// The component_async fuzz target's input and oracle (ComponentFuzzTargets.hpp's runAsync()): how an input
// decodes, and that every scenario runs to a result, the same on every engine.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <set>
#include <span>
#include <string>

#include "ComponentFuzzTargets.hpp"
#include <isoline/runtime/ExecutionEngine.hpp>

using isoline::fuzz::component::AsyncInput;
using isoline::fuzz::component::AsyncScenario;
using isoline::fuzz::component::AsyncScenarios;
using isoline::fuzz::component::decodeAsyncInput;
using isoline::fuzz::component::runAsync;
using isoline::fuzz::component::runAsyncOn;

namespace
{

/// The input of @p seed, @p scenario and @p parameters, as the target reads it.
[[nodiscard]] std::array<std::byte, 12> inputOf(uint64_t seed,
                                                uint8_t scenario,
                                                std::array<uint8_t, 3> parameters)
{
    auto bytes = std::array<std::byte, 12> {};
    for (auto const at: std::views::iota(std::size_t { 0 }, std::size_t { 8 }))
        bytes.at(at) = static_cast<std::byte>((seed >> (8 * at)) & 0xFFU);
    bytes.at(8) = static_cast<std::byte>(scenario);
    for (auto const at: std::views::iota(std::size_t { 0 }, parameters.size()))
        bytes.at(9 + at) = static_cast<std::byte>(parameters.at(at));
    return bytes;
}

} // namespace

TEST_CASE("ComponentFuzz.asyncInputDecodes")
{
    SECTION("an empty input is seed 0, the first row and its fallbacks")
    {
        auto const decoded = decodeAsyncInput({});
        auto const& row = AsyncScenarios.front();
        CHECK(decoded.seed == 0);
        CHECK(decoded.scenario == row.scenario);
        for (auto const at: std::views::iota(std::size_t { 0 }, row.parameters.size()))
            CHECK(decoded.parameters.at(at) == row.parameters.at(at).fallback);
    }
    SECTION("the seed is little-endian, the parameters clamped to their rows")
    {
        auto const bytes = inputOf(0x0102030405060708ULL, 2, { 200, 3, 0 });
        auto const decoded = decodeAsyncInput(bytes);
        auto const& row = AsyncScenarios.at(2);
        CHECK(decoded.seed == 0x0102030405060708ULL);
        CHECK(decoded.scenario == row.scenario);
        auto const& length = row.parameters.at(0);
        CHECK(decoded.parameters.at(0) == length.least + (200U % (length.most - length.least + 1U)));
        CHECK(decoded.parameters.at(1) == 3U);
        CHECK(decoded.parameters.at(2) == row.parameters.at(2).least);
    }
    SECTION("a scenario past the table wraps to a row")
    {
        auto const bytes = inputOf(0, 255, { 0, 0, 0 });
        CHECK(decodeAsyncInput(bytes).scenario == AsyncScenarios.at(255U % AsyncScenarios.size()).scenario);
    }
    SECTION("an empty input runs, and agrees")
    {
        CHECK(runAsync({}).has_value());
    }
}

TEST_CASE("ComponentFuzz.asyncScenariosReturnValues")
{
    // Every scenario at its fallbacks returns a value on the reference engine, under two seeds: a scenario
    // that always trapped would test nothing but the trap.
    auto const& row = GENERATE(from_range(AsyncScenarios));
    auto const seed = GENERATE(uint64_t { 0 }, uint64_t { 0x9E3779B97F4A7C15ULL });
    auto input = AsyncInput { .seed = seed, .scenario = row.scenario };
    for (auto const at: std::views::iota(std::size_t { 0 }, row.parameters.size()))
        input.parameters.at(at) = row.parameters.at(at).fallback;
    CAPTURE(row.exportName, seed);
    auto const outcome = runAsyncOn(input, isoline::runtime::ExecutionEngine::Reference);
    if (!outcome)
        UNSCOPED_INFO(outcome.error());
    REQUIRE(outcome.has_value());
    CHECK(outcome->starts_with("value "));
}

TEST_CASE("ComponentFuzz.asyncScenariosAgree")
{
    auto const scenario = GENERATE(range(uint8_t { 0 }, static_cast<uint8_t>(AsyncScenarios.size())));
    auto const seed = GENERATE(uint64_t { 1 }, uint64_t { 42 });
    auto const bytes = inputOf(seed, scenario, { 5, 2, 1 });
    auto const agreed = runAsync(bytes);
    if (!agreed)
        UNSCOPED_INFO(agreed.error());
    CHECK(agreed.has_value());
}

TEST_CASE("ComponentFuzz.asyncSeedOrdersTheTicks")
{
    // The seed reaches the store's ticks: threads that yield to each other log another order under another
    // seed, so a fuzzed seed explores interleavings, not only parameters.
    auto outcomes = std::set<std::string> {};
    for (auto const seed: std::views::iota(uint64_t { 0 }, uint64_t { 8 }))
    {
        auto const input = AsyncInput { .seed = seed,
                                        .scenario = AsyncScenario::CooperativeYield,
                                        .parameters = { 6, 4, 0 } };
        auto const outcome = runAsyncOn(input, isoline::runtime::ExecutionEngine::Interpreter);
        REQUIRE(outcome.has_value());
        outcomes.insert(*outcome);
    }
    CHECK(outcomes.size() > 1);
}
