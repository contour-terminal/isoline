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
    consteval std::array<machine::ExpansionStep, Count> under(machine::ExpansionFacts facts,
                                                              std::array<machine::ExpansionStep, Count> steps)
    {
        for (auto& step: steps)
            step = when(facts, step);
        return steps;
    }

    /// @p sequences, one after another.
    template <std::size_t... Counts>
    consteval std::array<machine::ExpansionStep, (Counts + ...)> joined(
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

    /// What a landing pad opens with: the JumpTarget site's hardening, then the frame's context.
    inline constexpr auto LandingPadSequence =
        joined(under(ArmBtiCode, PaddedJumpTargetHardening), ContextReloadSteps);
    /// The unwound exit, which goes on at a landing pad: its hardening the ResumePop site's.
    inline constexpr auto ResumeSequence =
        joined(ResumeTestSteps, under(ArmGcsCode, ShadowStackResumeHardening), ResumeEntrySteps);

    // The tail entries: how each kind opens, moves the counts, and gives its caller's frame back.
    inline constexpr auto ReleasingEntry = joined(TailEntryOpenSteps,
                                                  TailEntryTestsSteps,
                                                  ReleasingCountsSteps,
                                                  TailEntryTakenSteps,
                                                  ReleasingCostSteps,
                                                  TailEntrySlowSteps);
    inline constexpr auto ChargingEntry = joined(TailEntryOpenSteps,
                                                 TailEntryTestsSteps,
                                                 ChargingCountsSteps,
                                                 TailEntryTakenSteps,
                                                 ChargingCostSteps,
                                                 TailEntrySlowSteps);
    inline constexpr auto EqualEntry = joined(TailEntryOpenSteps,
                                              TailEntryTestsSteps,
                                              EqualCountsSteps,
                                              TailEntryTakenSteps,
                                              EqualCostSteps,
                                              TailEntrySlowSteps);
    inline constexpr auto DispatchedEntry = joined(CallTargetSequence,
                                                   TailEntryFlagSteps,
                                                   TailEntryTestsSteps,
                                                   DispatchedCountsSteps,
                                                   TailEntryTakenSteps,
                                                   DispatchedCostSteps,
                                                   DispatchedSlowSteps);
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
    [[nodiscard]] consteval std::optional<Mnemonic> hardeningFormAt(HardeningSite site,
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
    [[nodiscard]] consteval std::optional<Mnemonic> placedFormAt(HardeningSite site,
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

    /// @return Whether the hardening rows place at every site, under every pads and signing scheme, what the
    ///         policy tables say. A consteval function, not a lambda: MSVC calls no immediate function of a
    ///         lambda's own values (C7595).
    [[nodiscard]] consteval bool hardeningRowsFollowThePolicy() noexcept
    {
        for (auto const pads: { LandingPads::None, LandingPads::Bti })
            for (auto const signing: { ReturnAddressSigning::None, ReturnAddressSigning::KeyASpModifier })
                for (auto const& site: SitePadTable)
                {
                    auto const row = OsHardeningRow { .abi = {}, .pads = pads, .signing = signing };
                    if (hardeningFormAt(site.site, hardeningFactsOf(row)) != placedFormAt(site.site, row))
                        return false;
                }
        return std::ranges::all_of(OsHardeningTable, [](OsHardeningRow const& row) {
            return row.signing == ReturnAddressSigning::None
                   || row.signing == ReturnAddressSigning::KeyASpModifier;
        });
    }
} // namespace detail

static_assert(
    detail::hardeningRowsFollowThePolicy(),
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

/// What a function's entry makes of its tail entries (#541's L5): whether they take the caller's release and
/// the function's own charge as one, and how that accounts for the frame. The one thing their steps ask of
/// the function besides its hardening, so that TailEntryTable answers it at build time: four entries are
/// emitted for every function.
enum class TailEntryShape : uint8_t
{
    Alone, ///< They give the caller's frame back and enter at the poll: no poll, no frame accounted for, a
           ///< wide cost.
    FusedCharge, ///< They move the counts by the two costs' difference.
    FusedCheck,  ///< They give the caller's whole frame back and test that the function's own fits.
};

/// How many TailEntryShapes there are.
inline constexpr auto TailEntryShapeCount =
    std::size_t { std::to_underlying(TailEntryShape::FusedCheck) + 1U };

/// The shape of the tail entries of a function of @p facts.
[[nodiscard]] constexpr TailEntryShape tailEntryShapeOf(machine::ExpansionFacts facts) noexcept
{
    using enum machine::ExpansionFact;
    if (!facts.containsAll(machine::ExpansionFacts { Charged, AccountsFrame })
        || facts.contains(LargeFrameCost))
        return TailEntryShape::Alone;
    return facts.contains(ChargesFrame) ? TailEntryShape::FusedCharge : TailEntryShape::FusedCheck;
}

/// One tail entry's steps for one shape: those of its kind (FrameRows.def) that a function of the shape
/// emits, asking nothing of it but its hardening.
class TailEntrySteps
{
  public:
    TailEntrySteps() = default;

    /// Those of @p steps that hold in a function of @p shape.
    constexpr TailEntrySteps(std::span<machine::ExpansionStep const> steps, TailEntryShape shape)
    {
        auto const held = heldIn(shape);
        for (auto const& step: steps)
        {
            if (!step.when.intersectedWith(Settled).empty()
                && !held.containsAll(step.when.intersectedWith(Settled)))
                continue;
            if (held.intersects(step.unless))
                continue;
            // A loop left without a body goes with it.
            if (step.kind == machine::ExpansionStepKind::EndForEach
                && _steps[_count - 1].kind == machine::ExpansionStepKind::ForEach)
            {
                --_count;
                continue;
            }
            auto& kept = _steps[_count++];
            kept = step;
            kept.when = step.when.without(Settled);
            kept.unless = step.unless.without(Settled);
        }
        machine::measure(std::span { _steps }.first(_count));
    }

    /// @return The steps.
    [[nodiscard]] constexpr std::span<machine::ExpansionStep const> used() const noexcept
    {
        return std::span { _steps }.first(_count);
    }

  private:
    /// The facts a shape settles.
    static constexpr auto Settled = machine::ExpansionFacts { machine::ExpansionFact::Charged,
                                                              machine::ExpansionFact::AccountsFrame,
                                                              machine::ExpansionFact::ChargesFrame,
                                                              machine::ExpansionFact::ChecksFrame,
                                                              machine::ExpansionFact::LargeFrameCost };

    /// @return Which of them hold in a function of @p shape; none in one of Alone, whose steps ask for two at
    /// once.
    [[nodiscard]] static constexpr machine::ExpansionFacts heldIn(TailEntryShape shape) noexcept
    {
        using enum machine::ExpansionFact;
        switch (shape)
        {
            case TailEntryShape::Alone: break;
            case TailEntryShape::FusedCharge:
                return machine::ExpansionFacts { Charged, AccountsFrame, ChargesFrame };
            case TailEntryShape::FusedCheck:
                return machine::ExpansionFacts { Charged, AccountsFrame, ChecksFrame };
        }
        return {};
    }

    std::array<machine::ExpansionStep, machine::MaxExpansionSteps> _steps {};
    std::size_t _count = 0;
};

/// One tail entry of a function: its kind and its steps by the function's shape.
struct TailEntryRow
{
    machine::TailEntryKind kind;                           ///< The kind; equal to its index.
    std::array<TailEntrySteps, TailEntryShapeCount> steps; ///< Per TailEntryShape.
};

/// Every tail entry a function has, at its TailEntryKind's index (#541's L5).
inline constexpr auto TailEntryTable = [] {
    using enum TailEntryShape;
    auto const rowOf = [](machine::TailEntryKind kind, std::span<machine::ExpansionStep const> steps) {
        return TailEntryRow { .kind = kind,
                              .steps = { TailEntrySteps { steps, Alone },
                                         TailEntrySteps { steps, FusedCharge },
                                         TailEntrySteps { steps, FusedCheck } } };
    };
    return std::to_array<TailEntryRow>({
        rowOf(machine::TailEntryKind::Releasing, frameRows::ReleasingEntry),
        rowOf(machine::TailEntryKind::Charging, frameRows::ChargingEntry),
        rowOf(machine::TailEntryKind::Equal, frameRows::EqualEntry),
        rowOf(machine::TailEntryKind::Dispatched, frameRows::DispatchedEntry),
    });
}();

/// The steps of TailEntryTable's entry @p Entry / TailEntryShapeCount in the shape @p Entry %
/// TailEntryShapeCount, a source of a compiled walk (machine::compiledExpansion()).
template <std::size_t Entry>
struct TailEntryStepsOf
{
    /// @return The entry's steps in the shape.
    [[nodiscard]] static consteval std::span<machine::ExpansionStep const> steps() noexcept
    {
        return TailEntryTable[Entry / TailEntryShapeCount].steps[Entry % TailEntryShapeCount].used();
    }
};

static_assert(TailEntryTable.size() == machine::TailEntryKinds
                  && std::ranges::all_of(std::views::iota(std::size_t { 0 }, TailEntryTable.size()),
                                         [](std::size_t index) {
                                             auto const& row = TailEntryTable[index];
                                             return std::to_underlying(row.kind) == index
                                                    && std::ranges::all_of(
                                                        row.steps, [](TailEntrySteps const& steps) {
                                                            return machine::isWellFormedExpansion(
                                                                       steps.used())
                                                                   == machine::ExpansionWellFormedness::Ok;
                                                        });
                                         }),
              "there must be one tail entry per kind, at its index, well formed in every shape");

static_assert(
    machine::isWellFormedExpansion(frameRows::CallTargetSequence) == machine::ExpansionWellFormedness::Ok
        && machine::isWellFormedExpansion(frameRows::AllocationSteps) == machine::ExpansionWellFormedness::Ok
        && machine::isWellFormedExpansion(frameRows::BuiltFrameSteps) == machine::ExpansionWellFormedness::Ok
        && machine::isWellFormedExpansion(frameRows::LandingPadSequence)
               == machine::ExpansionWellFormedness::Ok
        && machine::isWellFormedExpansion(frameRows::ResumeSequence) == machine::ExpansionWellFormedness::Ok
        && machine::isWellFormedExpansion(frameRows::PendingExitSteps)
               == machine::ExpansionWellFormedness::Ok,
    "a call target's opening, a stack allocation, a built frame's description and an exception's way back "
    "must be "
    "well formed");

static_assert(
    [] {
        // The epilogue holds the BeforeReturn site's hardening itself: ExpansionRows.def comes before the
        // rows here. The row by its namespace name: MSVC does not let a lambda without captures read a
        // local reference (C3493).
        return std::ranges::any_of(expansionRowOf(Pseudo::Return).used(),
                                   [](machine::ExpansionStep const& step) {
                                       auto const& hardening = frameRows::AuthenticatedReturnHardening[0];
                                       return step.kind == hardening.kind && step.form == hardening.form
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
