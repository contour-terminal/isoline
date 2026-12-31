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

    /// What a run's modules make its calls cost.
    struct RunShape
    {
        uint64_t maxSteps = FuzzLimits.maxSteps; ///< The least of the modules' fuzzLimitsFor().
        uint64_t functionExports = 0;            ///< Each is called DifferentialRunner::CallRounds times.
        uint64_t instantiations = 0;             ///< One per module: its start function.
        std::size_t longestBody = 1;             ///< The instructions of the longest body of any.
    };

    /// Counts @p module into @p shape.
    void add(RunShape& shape, validate::ValidatedModule const& module)
    {
        auto const& decoded = module.module();
        shape.maxSteps = std::min(shape.maxSteps, fuzzLimitsFor(module).maxSteps);
        shape.functionExports += static_cast<uint64_t>(
            std::ranges::count(decoded.exports, binary::ExternKind::Func, [](binary::Export const& entry) {
                return entry.kind;
            }));
        ++shape.instantiations;
        for (auto const& function: decoded.code)
            shape.longestBody = std::max(shape.longestBody, function.body.size());
    }

    /// laneLimitsFor() of a run of @p shape.
    [[nodiscard]] runtime::StoreLimits limitsOf(RunShape const& shape,
                                                std::span<Participant const> participants,
                                                uint64_t slowdown)
    {
        // The planned interruption of the observed mode is one call more.
        auto const calls =
            (shape.functionExports * DifferentialRunner::CallRounds) + shape.instantiations + 1;
        // As many as the runner runs: the ones it is given and the references it adds.
        auto const participantCount = participants.size() + addedReferenceChoices(participants).size();
        auto const runs =
            static_cast<uint64_t>(std::max(participantCount, std::size_t { 1 })) * ObservationModeCount;
        auto const callInstructions = laneInstructionBudget(slowdown) / (runs * calls);
        auto limits = FuzzLimits;
        limits.maxSteps =
            std::min(shape.maxSteps, std::max(uint64_t { 1 }, callInstructions / shape.longestBody));
        return limits;
    }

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
    auto shape = RunShape {};
    add(shape, module);
    return limitsOf(shape, participants, slowdown);
}

runtime::StoreLimits laneLimitsFor(std::span<LoadedModule const> modules,
                                   std::span<Participant const> participants,
                                   uint64_t slowdown)
{
    auto shape = RunShape {};
    for (auto const& linked: modules)
        add(shape, *linked.module);
    return limitsOf(shape, participants, slowdown);
}

} // namespace isoline::differential
