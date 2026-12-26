// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's frames as post-allocation steps (#541's L3, machine/Frames.hpp), rows of FrameRows.def: the
// hardening each site carries (HardeningTable: BTI's landing pads, the return address's signing and
// authentication, the resume sequence's shadow-stack pop), which Hardening.hpp's policy tables state too and
// verifyLandingPads() checks, and one frame row per OS ABI (FrameRowTable): the prologue, the CallTarget
// site's hardening spliced in after the frame's record, what a tail entry repeats of it from the native stack
// check on, and the epilogue, Pseudo::Return's row. FunctionLowering interprets them (prologue(),
// Lowering.hpp).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/ExpansionRows.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/Frames.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::arm64
{

namespace frameRows
{
    using namespace expansionRows;

    // Each hardening's steps, and each sequence's, as an array of its own.
#define ISOLINE_ARM64_HARDENING_ROW(Name, Site, Facts, ...) \
    inline constexpr auto Name##Hardening = std::to_array<machine::ExpansionStep>({ __VA_ARGS__ });
#define ISOLINE_ARM64_FRAME_SEQUENCE(Name, ...) \
    inline constexpr auto Name##Steps =         \
        machine::measured(std::to_array<machine::ExpansionStep>({ __VA_ARGS__ }));
#define ISOLINE_ARM64_FRAME_ROW(Abi)
#include <isoline/compiler/arm64/FrameRows.def>
#undef ISOLINE_ARM64_FRAME_ROW
#undef ISOLINE_ARM64_FRAME_SEQUENCE
#undef ISOLINE_ARM64_HARDENING_ROW

    /// @p steps, each emitted only where @p facts hold too.
    template <std::size_t Count>
    constexpr std::array<machine::ExpansionStep, Count> under(machine::ExpansionFacts facts,
                                                              std::array<machine::ExpansionStep, Count> steps)
    {
        for (auto& step: steps)
            step = when(facts, step);
        return steps;
    }

    /// @p sequences, one after another.
    template <std::size_t... Counts>
    constexpr std::array<machine::ExpansionStep, (Counts + ...)> joined(
        std::array<machine::ExpansionStep, Counts> const&... sequences)
    {
        auto steps = std::array<machine::ExpansionStep, (Counts + ...)> {};
        auto end = steps.begin();
        ((end = std::ranges::copy(sequences, end).out), ...);
        return machine::measured(steps);
    }

    /// What every call target opens with: its frame's record, the CallTarget site's hardening where its facts
    /// hold.
    inline constexpr auto CallTargetSequence = joined(PrologueRecordSteps,
                                                      under(ArmPacCode, SignedCallTargetHardening),
                                                      under(ArmBtiCode, PaddedCallTargetHardening));
    /// The prologue: a call target, then the entry's poll and charge.
    inline constexpr auto PrologueSequence = joined(CallTargetSequence, PrologueSteps);
    /// What follows the entry's charge: the native stack check, the saves, the body, the context slot.
    inline constexpr auto BodyEntrySequence =
        joined(NativeCheckAndSavesSteps, AllocationSteps, ContextStoreSteps);
} // namespace frameRows

/// Every hardening row (FrameRows.def), each site's steps where its facts hold, in HardeningSite order.
inline constexpr auto HardeningTable = std::to_array<machine::HardeningRow<HardeningSite>>({
#define ISOLINE_ARM64_HARDENING_ROW(Name, Site, Facts, ...) \
    { .site = HardeningSite::Site, .when = frameRows::Facts, .steps = frameRows::Name##Hardening },
#define ISOLINE_ARM64_FRAME_SEQUENCE(Name, ...)
#define ISOLINE_ARM64_FRAME_ROW(Abi)
#include <isoline/compiler/arm64/FrameRows.def>
#undef ISOLINE_ARM64_FRAME_ROW
#undef ISOLINE_ARM64_FRAME_SEQUENCE
#undef ISOLINE_ARM64_HARDENING_ROW
});

static_assert(machine::isWellFormedHardeningTable<HardeningSite>(HardeningTable),
              "every arm64 hardening row must be a well-formed body in line, under some fact");

static_assert(std::ranges::is_sorted(HardeningTable, {}, &machine::HardeningRow<HardeningSite>::site),
              "HardeningTable's rows must be in HardeningSite order");

/// The facts of code hardened as @p row asks: ArmBti under its landing pads, ArmPac under its signing scheme,
/// and ArmGcs always, whose code tests at run time whether the guarded control stack is on.
[[nodiscard]] constexpr machine::ExpansionFacts hardeningFactsOf(OsHardeningRow const& row) noexcept
{
    auto facts = machine::ExpansionFacts { machine::ExpansionFact::ArmGcs };
    if (row.pads == LandingPads::Bti)
        facts = facts.with(machine::ExpansionFact::ArmBti);
    if (row.signing != ReturnAddressSigning::None)
        facts = facts.with(machine::ExpansionFact::ArmPac);
    return facts;
}

namespace detail
{
    /// The one instruction HardeningTable's rows place at @p site under @p facts; none where they place none.
    [[nodiscard]] constexpr std::optional<Mnemonic> hardeningFormAt(HardeningSite site,
                                                                    machine::ExpansionFacts facts) noexcept
    {
        for (auto const& row: HardeningTable)
            if (row.site == site && facts.containsAll(row.when))
                for (auto const& step: row.steps)
                    if (step.kind == machine::ExpansionStepKind::Instruction && step.holdsUnder(facts))
                        return static_cast<Mnemonic>(step.form);
        return std::nullopt;
    }

    /// The same by the policy tables (Hardening.hpp), as placementOf() reads them.
    [[nodiscard]] constexpr std::optional<Mnemonic> placedFormAt(HardeningSite site,
                                                                 OsHardeningRow const& row) noexcept
    {
        for (auto const& placement: SigningPlacementTable)
            if (placement.signing == row.signing && placement.site == site)
                return placement.form;
        for (auto const& placement: PadPlacementTable)
            if (placement.pads == row.pads && placement.site == site)
                return placement.form;
        return std::nullopt;
    }
} // namespace detail

static_assert(
    [] {
        for (auto const pads: { LandingPads::None, LandingPads::Bti })
            for (auto const signing: { ReturnAddressSigning::None, ReturnAddressSigning::KeyASpModifier })
                for (auto const& site: SitePadTable)
                {
                    auto const row = OsHardeningRow { .abi = {}, .pads = pads, .signing = signing };
                    if (detail::hardeningFormAt(site.site, hardeningFactsOf(row))
                        != detail::placedFormAt(site.site, row))
                        return false;
                }
        return std::ranges::all_of(OsHardeningTable, [](OsHardeningRow const& row) {
            return row.signing == ReturnAddressSigning::None
                   || row.signing == ReturnAddressSigning::KeyASpModifier;
        });
    }(),
    "the hardening rows must place what the policy tables say, which the verifier checks the code against");

/// Every OS ABI's frame (FrameRows.def), at its index. A tail call's leave is its own rows'
/// (ExpansionRows.def).
inline constexpr auto FrameRowTable = std::to_array<machine::FrameRow>({
#define ISOLINE_ARM64_HARDENING_ROW(Name, Site, Facts, ...)
#define ISOLINE_ARM64_FRAME_SEQUENCE(Name, ...)
#define ISOLINE_ARM64_FRAME_ROW(Abi)                     \
    { .abi = machine::OperatingSystemAbi::Abi,           \
      .prologue = frameRows::PrologueSequence,           \
      .bodyEntry = frameRows::BodyEntrySequence,         \
      .epilogue = expansionRowOf(Pseudo::Return).used(), \
      .tailLeave = {} },
#include <isoline/compiler/arm64/FrameRows.def>
#undef ISOLINE_ARM64_FRAME_ROW
#undef ISOLINE_ARM64_FRAME_SEQUENCE
#undef ISOLINE_ARM64_HARDENING_ROW
});

static_assert(machine::isWellFormedFrameTable(FrameRowTable),
              "arm64's frame rows must be one per OS ABI, at its index, each sequence well formed");

static_assert(
    machine::isWellFormedExpansion(frameRows::CallTargetSequence) == machine::ExpansionWellFormedness::Ok
        && machine::isWellFormedExpansion(frameRows::AllocationSteps) == machine::ExpansionWellFormedness::Ok
        && machine::isWellFormedExpansion(frameRows::BuiltFrameSteps) == machine::ExpansionWellFormedness::Ok,
    "a call target's opening, a stack allocation and a built frame's description must be well formed");

static_assert(
    [] {
        // The epilogue holds the BeforeReturn site's hardening itself: ExpansionRows.def comes before the
        // rows here.
        constexpr auto& Row = frameRows::AuthenticatedReturnHardening;
        return std::ranges::any_of(expansionRowOf(Pseudo::Return).used(),
                                   [](machine::ExpansionStep const& step) {
                                       return step.kind == Row[0].kind && step.form == Row[0].form
                                              && step.when == frameRows::ArmPacCode;
                                   });
    }(),
    "the epilogue must authenticate the return address as the BeforeReturn site's hardening row does");

/// The frame row of @p abi.
[[nodiscard]] constexpr machine::FrameRow const& frameRowOf(machine::OperatingSystemAbi abi) noexcept
{
    return FrameRowTable[std::to_underlying(abi)];
}

} // namespace isoline::compiler::arm64
