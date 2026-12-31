// SPDX-License-Identifier: Apache-2.0
#include "WorkBudget.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ranges>
#include <span>
#include <string_view>

#include "DifferentialRunner.hpp"
#include "Observation.hpp"
#include <isoline/binary/Module.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::differential
{

namespace
{

    /// This build's row: a build without one does not compile.
    constexpr auto ThisBuildRow = std::ranges::find(
        BuildCosts, std::string_view { ISOLINE_DIFFERENTIAL_SANITIZER }, &BuildCostRow::sanitizer);
    static_assert(ThisBuildRow != BuildCosts.end(), "BuildCosts has no row of this build's ISOLINE_SANITIZE");

    /// The calls of a run besides DifferentialRunner::CallRounds of each function export: the instantiation
    /// (the start function), and the planned interruption of the observed mode.
    constexpr auto CallsBesideTheRounds = uint64_t { 2 };

} // namespace

BuildCostRow const& thisBuild() noexcept
{
    return *ThisBuildRow;
}

std::unique_ptr<garbagecollection::ICollector> makeBudgetedStressCollector()
{
    return garbagecollection::testing::makeStressCollectorWithin(
        garbagecollection::testing::StressBudget { .units = stressCollectionBudget(thisBuild().slowdown) });
}

runtime::StoreLimits laneLimitsFor(std::span<std::byte const> module,
                                   std::span<Participant const> participants,
                                   uint64_t slowdown)
{
    auto const loaded = loadForComparison(module);
    return loaded ? laneLimitsFor(**loaded, participants, slowdown) : FuzzLimits;
}

runtime::StoreLimits laneLimitsFor(validate::ValidatedModule const& module,
                                   std::span<Participant const> participants,
                                   uint64_t slowdown)
{
    auto limits = fuzzLimitsFor(module);
    auto const& decoded = module.module();
    auto longest = std::size_t { 1 };
    for (auto const& function: decoded.code)
        longest = std::max(longest, function.body.size());
    auto const exports = static_cast<uint64_t>(std::ranges::count(
        decoded.exports, binary::ExternKind::Func, [](binary::Export const& entry) { return entry.kind; }));
    auto const calls = (exports * DifferentialRunner::CallRounds) + CallsBesideTheRounds;
    // As many as the runner runs: the ones it is given and the references it adds.
    auto const participantCount = participants.size() + addedReferenceChoices(participants).size();
    auto const runs =
        static_cast<uint64_t>(std::max(participantCount, std::size_t { 1 })) * ObservationModeCount;
    auto const callInstructions = laneInstructionBudget(slowdown) / (runs * calls);
    limits.maxSteps = std::min(limits.maxSteps, std::max(uint64_t { 1 }, callInstructions / longest));
    return limits;
}

} // namespace isoline::differential
