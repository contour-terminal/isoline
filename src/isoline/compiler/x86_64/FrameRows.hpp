// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's frames as post-allocation steps (#541's L3, machine/Frames.hpp), rows of FrameRows.def: the
// hardening Intel CET adds at its sites (HardeningTable: the landing pads' endbr64, the resume sequence's
// shadow-stack pop), and one frame row per OS ABI (FrameRowTable): the prologue, the FunctionEntry site's
// hardening spliced in after the frame's record, what the prologue runs past its entry's checks, and the
// epilogue, Pseudo::Return's row. The encoder interprets them (enterFrame(), leaveFrame(), Lowering.hpp).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/Frames.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/ExpansionRows.hpp>

namespace isoline::compiler::x86_64
{

/// Where x86-64's hardening adds steps (HardeningTable).
enum class HardeningSite : uint8_t
{
    FunctionEntry, ///< A function's first instruction, past its frame's record.
    LandingPad,    ///< A landing pad's first instruction, which the resume sequence jumps to.
    ResumePop,     ///< The resume sequence, before it switches to the catching frame: the shadow stack's pop.
};

namespace frameRows
{
    using namespace expansionRows;

    // Each site's steps and the facts they are emitted under, and each sequence's steps, as an array of its
    // own.
#define ISOLINE_X86_64_HARDENING_ROW(Site, Facts, ...)                                              \
    inline constexpr auto Site##Hardening = std::to_array<machine::ExpansionStep>({ __VA_ARGS__ }); \
    inline constexpr auto Site##HardeningFacts = (Facts);
#define ISOLINE_X86_64_FRAME_SEQUENCE(Name, ...) \
    inline constexpr auto Name##Steps = std::to_array<machine::ExpansionStep>({ __VA_ARGS__ });
#define ISOLINE_X86_64_FRAME_ROW(Abi)
#include <isoline/compiler/x86_64/FrameRows.def>
#undef ISOLINE_X86_64_FRAME_ROW
#undef ISOLINE_X86_64_FRAME_SEQUENCE
#undef ISOLINE_X86_64_HARDENING_ROW

    /// @p steps, each emitted only where @p facts hold too.
    template <std::size_t Count>
    constexpr std::array<machine::ExpansionStep, Count> under(machine::ExpansionFacts facts,
                                                              std::array<machine::ExpansionStep, Count> steps)
    {
        for (auto& step: steps)
            step = when(facts, step);
        return steps;
    }

    /// @p first, then @p second, then @p third.
    template <std::size_t First, std::size_t Second, std::size_t Third>
    constexpr std::array<machine::ExpansionStep, First + Second + Third> joined(
        std::array<machine::ExpansionStep, First> const& first,
        std::array<machine::ExpansionStep, Second> const& second,
        std::array<machine::ExpansionStep, Third> const& third)
    {
        auto steps = std::array<machine::ExpansionStep, First + Second + Third> {};
        auto const end = std::ranges::copy(first, steps.begin()).out;
        std::ranges::copy(third, std::ranges::copy(second, end).out);
        return steps;
    }

    /// The prologue: the frame's record, the FunctionEntry site's hardening where its facts hold, the rest.
    inline constexpr auto PrologueSequence = joined(
        PrologueRecordSteps, under(FunctionEntryHardeningFacts, FunctionEntryHardening), PrologueSteps);

    /// What a landing pad opens with (#541's L6): the LandingPad site's hardening, then the frame's context.
    inline constexpr auto LandingPadSequence = joined(std::array<machine::ExpansionStep, 0> {},
                                                      under(LandingPadHardeningFacts, LandingPadHardening),
                                                      ContextReloadSteps);
    /// The unwound exit, which goes on at a landing pad (#541's L6): its hardening the ResumePop site's.
    inline constexpr auto ResumeSequence =
        joined(ResumeTestSteps, under(ResumePopHardeningFacts, ResumePopHardening), ResumeEntrySteps);
} // namespace frameRows

/// Every hardening row (FrameRows.def), each site's steps where its facts hold.
inline constexpr auto HardeningTable = std::to_array<machine::HardeningRow<HardeningSite>>({
#define ISOLINE_X86_64_HARDENING_ROW(Site, Facts, ...) \
    { .site = HardeningSite::Site,                     \
      .when = frameRows::Site##HardeningFacts,         \
      .steps = frameRows::Site##Hardening },
#define ISOLINE_X86_64_FRAME_SEQUENCE(Name, ...)
#define ISOLINE_X86_64_FRAME_ROW(Abi)
#include <isoline/compiler/x86_64/FrameRows.def>
#undef ISOLINE_X86_64_FRAME_ROW
#undef ISOLINE_X86_64_FRAME_SEQUENCE
#undef ISOLINE_X86_64_HARDENING_ROW
});

static_assert(machine::isWellFormedHardeningTable<HardeningSite>(HardeningTable),
              "every x86-64 hardening row must be a well-formed body in line, under some fact");

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: HardeningTable)
            if (std::to_underlying(row.site) != index++)
                return false;
        return index == std::size_t { std::to_underlying(HardeningSite::ResumePop) } + 1;
    }(),
    "HardeningTable holds one row per HardeningSite, at its index");

/// Every OS ABI's frame (FrameRows.def), at its index: a tail call's leave its TailLeave (#541's L5). x86-64
/// has no tail entry past the checks (a call of the function itself enters at its first instruction), so its
/// body entry is what the prologue runs past them.
inline constexpr auto FrameRowTable = std::to_array<machine::FrameRow>({
#define ISOLINE_X86_64_HARDENING_ROW(Site, Facts, ...)
#define ISOLINE_X86_64_FRAME_SEQUENCE(Name, ...)
#define ISOLINE_X86_64_FRAME_ROW(Abi)                    \
    { .abi = machine::OperatingSystemAbi::Abi,           \
      .prologue = frameRows::PrologueSequence,           \
      .bodyEntry = frameRows::BodyEntrySteps,            \
      .epilogue = expansionRowOf(Pseudo::Return).used(), \
      .tailLeave = frameRows::TailLeaveSteps },
#include <isoline/compiler/x86_64/FrameRows.def>
#undef ISOLINE_X86_64_FRAME_ROW
#undef ISOLINE_X86_64_FRAME_SEQUENCE
#undef ISOLINE_X86_64_HARDENING_ROW
});

static_assert(machine::isWellFormedFrameTable(FrameRowTable),
              "x86-64's frame rows must be one per OS ABI, at its index, each sequence well formed");

static_assert(machine::isWellFormedExpansion(frameRows::LandingPadSequence)
                      == machine::ExpansionWellFormedness::Ok
                  && machine::isWellFormedExpansion(frameRows::ResumeSequence)
                         == machine::ExpansionWellFormedness::Ok,
              "a landing pad's sequence and the resume sequence must be well formed bodies");

/// One out-of-line section of the prologue, as the encoder places it: its steps, whether it goes back past
/// the poll (FunctionLabel::Resume), and the facts every step of it that emits anything needs, so that a
/// function whose facts lack them places nothing (made at build time, not per function).
struct PrologueSection
{
    std::span<machine::ExpansionStep const> steps; ///< Its steps (machine::deferredSectionOf()).
    bool resumes = false;                          ///< Whether a step names FunctionLabel::Resume.
    machine::ExpansionFacts needs {};              ///< The facts all its emitting steps hold under.
};

/// The prologue's sections, by their Defer's label: none where no Defer has it.
inline constexpr auto PrologueSections = [] {
    auto sections = std::array<PrologueSection, machine::MaxExpansionLabels> {};
    for (auto const entry: std::views::iota(std::size_t { 0 }, machine::MaxExpansionLabels))
    {
        auto const steps =
            machine::deferredSectionOf(frameRows::PrologueSequence, static_cast<uint8_t>(entry));
        auto needs = std::optional<machine::ExpansionFacts> {};
        for (auto const& step: steps)
            if (step.kind != machine::ExpansionStepKind::ForEach
                && step.kind != machine::ExpansionStepKind::EndForEach)
                needs = needs ? needs->intersectedWith(step.when) : step.when;
        sections[entry] = PrologueSection {
            .steps = steps,
            .resumes = machine::namesFunctionLabel(steps, machine::FunctionLabel::Resume),
            .needs = needs.value_or(machine::ExpansionFacts {}),
        };
    }
    return sections;
}();

/// The frame row of @p abi.
[[nodiscard]] constexpr machine::FrameRow const& frameRowOf(machine::OperatingSystemAbi abi) noexcept
{
    return FrameRowTable[std::to_underlying(abi)];
}

} // namespace isoline::compiler::x86_64
