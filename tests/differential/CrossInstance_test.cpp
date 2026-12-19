// SPDX-License-Identifier: Apache-2.0
#include <core/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>

#include "Corpus.hpp"
#include "CrossInstance.hpp"
#include "DifferentialRunner.hpp"
#include "Observation.hpp"
#include "TypedInvocation.hpp"
#include <isoline/execution/CpuFeatureProbe.hpp>

using namespace isoline;
using namespace isoline::differential;

namespace
{

/// How many random pairs a run compares: one row per run, named as ISOLINE_CROSS_INSTANCE_SEEDS names it. The
/// unit run's few by default; the differential label's ctest entry (CI's differential job, nightly) its many.
struct SeedCountRow
{
    std::string_view name; ///< What ISOLINE_CROSS_INSTANCE_SEEDS spells it as.
    uint32_t seeds;        ///< How many pairs.
};

constexpr auto SeedCountTable = std::to_array<SeedCountRow>({
    { .name = "unit", .seeds = 48 },
    { .name = "differential", .seeds = 2'000 },
});

/// The arguments each export of a pair's consumer is called with: 0, which every division by its low bits
/// traps on, small ones, and the ends.
constexpr auto PairArguments = std::to_array<uint32_t>({ 0, 1, 2, 7, 41, 0x7FFF'FFFF, 0xFFFF'FFFB });

/// The row ISOLINE_CROSS_INSTANCE_SEEDS names, the unit run's when it names none.
[[nodiscard]] SeedCountRow const& seedCountRow()
{
    auto const name = core::LiveEnvironment {}.get("ISOLINE_CROSS_INSTANCE_SEEDS").value_or("unit");
    auto const row = std::ranges::find(SeedCountTable, name, &SeedCountRow::name);
    REQUIRE(row != SeedCountTable.end());
    return *row;
}

} // namespace

TEST_CASE("Differential.crossInstanceTailCallsAgree")
{
    // Random pairs of instances (generateInstancePair()): a consumer reaching a provider by return_call of an
    // import, return_call_indirect through the provider's table and through its own table of imports,
    // return_call_ref and call_ref of an import's reference, every callee reading its own instance's global
    // and memory and every caller its own after the call. Every engine of the host (the reference, the
    // interpreters and the compiled engine for the host's architecture), in both lanes, agrees call by call
    // and on both instances' globals and memories: a callee run in its caller's context, or a caller left in
    // its callee's, reads the other instance's state (P5b Decision D7, the dispatch rows' context load). The
    // fuzz targets generate one module at a time, so this is what covers cross-instance calls until a
    // linked-pair target exists (docs/fuzzing.md).
    auto const& row = seedCountRow();
    auto const typedCalls = std::make_shared<std::atomic<uint64_t>>(0);
    for (auto const seed: std::views::iota(uint64_t { 0 }, uint64_t { row.seeds }))
    {
        auto const pair = generateInstancePair(seed);
        for (auto const lane: EveryLane)
        {
            auto participants = everyEngine(lane);
            if (hasCompiledEngine())
                participants.push_back(
                    typedParticipant(modeOf(lane), execution::HostCpuFeatureProbe {}.features(), typedCalls));
            auto const expected = instancePairCalls(participants.front(), lane, pair, PairArguments);
            INFO("seed " << seed << " in lane " << nameOf(lane) << "\n" << pair.provider << pair.consumer);
            REQUIRE(expected.has_value());
            for (auto const& participant: participants | std::views::drop(1))
            {
                INFO(participant.name);
                auto const actual = instancePairCalls(participant, lane, pair, PairArguments);
                REQUIRE(actual.has_value());
                CHECK(*actual == *expected);
            }
        }
    }
    CHECK((typedCalls->load() > 0) == (hasCompiledEngine() && hasTypedInvocation()));
}

TEST_CASE("Differential.crossInstancePairsReachEveryCrossing")
{
    // The pairs a run compares reach every crossing: each consumer body and export call of
    // generateInstancePair() occurs.
    auto const& row = seedCountRow();
    auto crossings = std::to_array<std::pair<std::string_view, bool>>({
        { "(return_call $ip", false },
        { "(return_call_indirect $theirs", false },
        { "(return_call_indirect $mine", false },
        { "(return_call_ref $u", false },
        { "(call_ref $u (local.get 0) (ref.func $ip", false },
        { "(call_ref $u (local.get 0) (ref.func $c", false },
        { "(call_indirect $mine", false },
    });
    for (auto const seed: std::views::iota(uint64_t { 0 }, uint64_t { row.seeds }))
    {
        auto const pair = generateInstancePair(seed);
        for (auto& [text, reached]: crossings)
            reached = reached || pair.consumer.contains(text);
    }
    for (auto const& [text, reached]: crossings)
    {
        INFO(text);
        CHECK(reached);
    }
}
