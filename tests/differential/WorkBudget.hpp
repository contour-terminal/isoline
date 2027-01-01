// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "Corpus.hpp"
#include "Observation.hpp"
#include <isoline/runtime/Limits.hpp>
#include <isoline/validate/ValidatedModule.hpp>

// How much work one fuzz input may make the differential harness do: sized from libFuzzer's timeout and the
// build, so that a slow but legal input ends in StepLimitExceeded, which every engine must agree on, well
// inside the timeout. A timeout then means work no step charges (a hang), never a slow input.

namespace isoline::differential
{

/// The -timeout, in seconds, every libFuzzer run of the differential target gives (CI's fuzz smoke,
/// docs/fuzzing.md): what an input's work is sized from.
inline constexpr auto FuzzTimeoutSeconds = uint64_t { 10 };

/// An input's work is sized to take 1/TimeoutShare of FuzzTimeoutSeconds on the machine
/// PlainInstructionsPerSecond was measured on; the rest is headroom for a loaded runner (CI's took 1.6 times
/// as long as a loaded workstation on the same input).
inline constexpr auto TimeoutShare = uint64_t { 4 };

/// The body instructions per second the slowest participant (the reference interpreter) runs in the plain
/// build, rounded down: 18 million measured on a tail-call loop of 19 instructions
/// (tests/fuzz/regressions/differential/timeout-global-get-tail-call-loop.bin), on a loaded workstation.
inline constexpr auto PlainInstructionsPerSecond = uint64_t { 16'000'000 };

/// What one function a generated module defines costs an input past its steps, in microseconds, on the
/// slowest host the differential target is fuzzed on (CI's arm64 runner, under ASan): every participant
/// compiles or lowers it in each observation mode, which no step charges. Measured on P6's campaign (run
/// 47285783484): an input of 4,178 empty functions and 20,566 globals took 12 s there, of which the
/// functions are 93 %, their share of its 2.1 s on an x86-64 workstation.
inline constexpr auto FunctionMicroseconds = uint64_t { 2'700 };

/// The most functions a generated module defines past its own, so that compiling and lowering them takes at
/// most FuzzTimeoutSeconds / TimeoutShare on the slowest host (FunctionMicroseconds): what
/// fuzz::GeneratorLimits::maxExtraFunctions is for the differential target in every build, so that an
/// input builds the same module in each.
/// @return The functions.
[[nodiscard]] constexpr uint32_t budgetedFunctions() noexcept
{
    constexpr auto MicrosecondsPerSecond = uint64_t { 1'000'000 };
    return static_cast<uint32_t>(FuzzTimeoutSeconds * MicrosecondsPerSecond
                                 / (TimeoutShare * FunctionMicroseconds));
}

/// What one global a GC module defines costs an input past its steps on the stress lane
/// (underStressCollector()), in microseconds, on the slowest host the differential target is fuzzed on:
/// StressCollector collects at every allocation, and each collection walks every global of the store, work no
/// step charges. Measured on P20b's campaign (gc-compiled-stress, runs 50595184573 and 50595186953): four
/// inputs of 12,463 to 32,766 globals timed out on either host, and took 0.31 to 0.92 ms per global under
/// ASan on an x86-64 workstation, which the runners match on that lane (3 to 4 inputs a second on either);
/// the worst, times 1.6 for a loaded runner, rounded up.
inline constexpr auto StressGlobalMicroseconds = uint64_t { 1'500 };

/// The most extra globals a GC module (GeneratorMode::GarbageCollection) defines, so that walking them at
/// every stress collection takes at most FuzzTimeoutSeconds / TimeoutShare on the slowest host
/// (StressGlobalMicroseconds): what fuzz::GeneratorLimits::maxGcExtraGlobals is for the differential target
/// in every build and on either collector, so that an input builds the same module on each.
/// @return The globals.
[[nodiscard]] constexpr uint32_t budgetedGcGlobals() noexcept
{
    constexpr auto MicrosecondsPerSecond = uint64_t { 1'000'000 };
    return static_cast<uint32_t>(FuzzTimeoutSeconds * MicrosecondsPerSecond
                                 / (TimeoutShare * StressGlobalMicroseconds));
}

/// How much slower a build runs an input than the plain one, and why.
struct BuildCostRow
{
    std::string_view sanitizer; ///< The build's ISOLINE_SANITIZE: empty for the plain build.
    uint64_t slowdown = 1;      ///< Its time for an input over the plain build's; at least 1.
    std::string_view reason;    ///< Where the factor comes from.
};

/// Every build, one row per ISOLINE_SANITIZE value (cmake/IsolineOptions.cmake).
inline constexpr auto BuildCosts = std::to_array<BuildCostRow>({
    { .sanitizer = "", .slowdown = 1, .reason = "the plain build: PlainInstructionsPerSecond's" },
    { .sanitizer = "address",
      .slowdown = 8,
      .reason = "ASan and UBSan: 3.6 times the plain build's time for one pass over every participant "
                "(measured, the same input), and libFuzzer's leak check runs an input that allocates more "
                "than it frees a second time" },
    { .sanitizer = "thread",
      .slowdown = 16,
      .reason = "TSan: no fuzz target builds under it; twice ASan's, as the unit run samples the spec "
                "binaries one in eight under it (tests/differential/CMakeLists.txt)" },
});

/// The row of the build this was compiled in.
/// @return BuildCosts' row of its ISOLINE_SANITIZE.
[[nodiscard]] BuildCostRow const& thisBuild() noexcept;

/// The observation modes every participant runs a module in (ObservationMode): Unobserved, then Observed.
inline constexpr auto ObservationModeCount = uint64_t { 2 };

/// The instructions one input may run in one lane, across every participant, observation mode and call:
/// FuzzTimeoutSeconds / TimeoutShare at PlainInstructionsPerSecond, over @p slowdown, shared by every lane
/// (EveryLane), so that a lane's limits do not depend on which lanes a run selects.
/// @param slowdown The build's BuildCostRow::slowdown.
/// @return The budget.
[[nodiscard]] constexpr uint64_t laneInstructionBudget(uint64_t slowdown) noexcept
{
    return FuzzTimeoutSeconds * PlainInstructionsPerSecond / (TimeoutShare * slowdown * EveryLane.size());
}

/// The limits one lane's stores get for a generated module: fuzzLimitsFor()'s, with maxSteps cut so that
/// every participant's every call of the module, in every observation mode, together run at most
/// laneInstructionBudget() instructions. A step is a poll, between two of which a body runs straight through
/// at most once, so a call runs at most its steps times the longest body's instructions; the calls are each
/// function export DifferentialRunner::CallRounds times, the instantiation, and the planned interruption.
/// The participants are the ones given and the ones DifferentialRunner adds to them
/// (addedReferenceChoices()), so a caller passes what it gives the runner and counts nothing itself.
/// A call keeps at least one step. A call nests to FuzzLimits.maxCallDepth at the most, and each frame's
/// entry is a step, so the steps bound the frames too.
/// @param module The module's bytes; one the harness does not compare gets FuzzLimits.
/// @param participants The participants the lane's runner is given; those it adds are counted too.
/// @param slowdown The build's BuildCostRow::slowdown (thisBuild()).
/// @return The limits.
[[nodiscard]] runtime::StoreLimits laneLimitsFor(std::span<std::byte const> module,
                                                 std::span<Participant const> participants,
                                                 uint64_t slowdown);

/// laneLimitsFor() of a module loadForComparison() already loaded, so that it is not decoded again.
/// @param module The loaded module.
/// @param participants The participants the lane's runner is given; those it adds are counted too.
/// @param slowdown The build's BuildCostRow::slowdown (thisBuild()).
/// @return The limits.
[[nodiscard]] runtime::StoreLimits laneLimitsFor(validate::ValidatedModule const& module,
                                                 std::span<Participant const> participants,
                                                 uint64_t slowdown);

/// laneLimitsFor() of modules a run links in one store: the calls are those of every module's exports, one
/// instantiation of each and the planned interruption, and a call, which may cross from one instance into
/// another at any step, runs at most its steps times the longest body of any. Within fuzzLimitsFor() of each.
/// @param modules The loaded modules.
/// @param participants The participants the lane's runner is given; those it adds are counted too.
/// @param slowdown The build's BuildCostRow::slowdown (thisBuild()).
/// @return The limits.
[[nodiscard]] runtime::StoreLimits laneLimitsFor(std::span<LoadedModule const> modules,
                                                 std::span<Participant const> participants,
                                                 uint64_t slowdown);

/// The units of collection work (garbagecollection::testing::StressBudget) the plain build does per second,
/// rounded down: ASan's 26 million measured on a workstation over a P20a campaign finding
/// (tests/fuzz/regressions/differential/timeout-stress-global-roots.bin: 9,680 stress collections of 32,774
/// global roots each in 13.6 s), times its BuildCosts slowdown, then halved for a loaded runner.
inline constexpr auto PlainCollectionUnitsPerSecond = uint64_t { 100'000'000 };

/// The stressed participants of a stress lane (underStressCollector()) its collection work is shared by: the
/// gc-stress row's, the reference and the fast interpreter under each of its three dispatches.
inline constexpr auto StressedParticipants = uint64_t { 4 };

/// The share of FuzzTimeoutSeconds a stress-lane input's stress collections are sized to take: half the
/// steps' (TimeoutShare), since the same input also runs its steps and its instantiations, on one participant
/// more than a plain lane; with TimeoutShare's, P20a's stress inputs took up to 2.3 s under ASan on a
/// workstation, past a quarter of the timeout.
inline constexpr auto StressTimeoutShare = TimeoutShare * 2;

/// The collection work one store of the stress lane may spend in stress collections, which charge no steps
/// (D5): FuzzTimeoutSeconds / StressTimeoutShare at PlainCollectionUnitsPerSecond, over @p slowdown, shared
/// by every lane, observation mode and stressed participant, as laneInstructionBudget() shares the steps'
/// time.
/// @param slowdown The build's BuildCostRow::slowdown.
/// @return The units.
[[nodiscard]] constexpr uint64_t stressCollectionBudget(uint64_t slowdown) noexcept
{
    return FuzzTimeoutSeconds * PlainCollectionUnitsPerSecond
           / (StressTimeoutShare * slowdown * EveryLane.size() * ObservationModeCount * StressedParticipants);
}

} // namespace isoline::differential
