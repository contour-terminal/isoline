// SPDX-License-Identifier: Apache-2.0
#pragma once

// #528's E8: the post-allocation step dialect. A pseudo-instruction that the register allocator sees as one
// instruction, with its operand constraints, and that expands into several after allocation (arm64's
// exclusive retry loops) states its body as ExpansionSteps: instructions over its allocated operands, the
// target's fixed scratch registers and immediates, and local labels bound and branched to. The steps name no
// virtual register, so no spill or reload can fall between two of them; isWellFormedExpansion() checks at
// build time that nothing else that touches memory stands between a load-exclusive and the store-exclusive
// that closes its pair, where it could clear the exclusive monitor and the loop never succeed. Each target
// interprets the steps (arm64's expandSteps()).

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>

namespace isoline::compiler::machine
{

/// What an ExpansionStep does.
enum class ExpansionStepKind : uint8_t
{
    Instruction, ///< A target instruction of `form` (expansionTableForm(): one its pseudo's operands choose).
    Bind,        ///< Binds the local label `label` here; emits nothing.
    BranchTo, ///< A branch instruction of `form` to the local label `label`: an ExpansionSlot::Label operand.
};

/// A value an ExpansionStep's operand names.
enum class ExpansionSlot : uint8_t
{
    Operand0,  ///< The pseudo-instruction's first operand, as the register allocator left it.
    Operand1,  ///< Its second operand.
    Operand2,  ///< Its third operand.
    Operand3,  ///< Its fourth operand.
    Operand4,  ///< Its fifth operand.
    Operand5,  ///< Its sixth operand.
    Scratch0,  ///< The target's first scratch register, which no allocated value holds.
    Scratch1,  ///< Its second scratch register.
    Zero,      ///< The zero register, read (or written, the value discarded).
    Immediate, ///< The immediate `value`.
    /// An immediate of the target's table, `value` which, chosen by the pseudo's operands as its table forms
    /// are (a narrow compare's zero-extension's top bit): no number of the row's.
    TableImmediate,
    Label, ///< The branch's local label, the step's `label`.
    None,  ///< No value: an unused operand.
};

/// What an ExpansionStep does to memory: what isWellFormedExpansion() judges a body by.
enum class ExpansionAccess : uint8_t
{
    None,           ///< No access: a register operation, a compare, a branch, clrex.
    LoadExclusive,  ///< A load-exclusive, which opens an exclusive pair (arm64's ldaxr).
    StoreExclusive, ///< A store-exclusive, which closes it (arm64's stlxr).
    Memory,         ///< Any other load or store.
    Spill,          ///< A spill or a reload.
};

/// One operand of an ExpansionStep.
struct ExpansionOperand
{
    ExpansionSlot slot = ExpansionSlot::None; ///< The value it names.
    int32_t value = 0;                        ///< Immediate: the value; TableImmediate: which.
};

/// The most operands an ExpansionStep takes.
inline constexpr auto MaxExpansionOperands = std::size_t { 4 };

/// The most local labels one body binds.
inline constexpr auto MaxExpansionLabels = std::size_t { 4 };

/// The most steps one body has.
inline constexpr auto MaxExpansionSteps = std::size_t { 12 };

/// The first form value that names a form of the target's table rather than an instruction of its own: the
/// form the pseudo's operands choose (the access's width, the operation), expansionTableForm()'s.
inline constexpr auto ExpansionTableFormBase = uint16_t { 0xFF00 };

/// The form value of the target's table form @p which.
[[nodiscard]] constexpr uint16_t expansionTableForm(uint8_t which) noexcept
{
    return static_cast<uint16_t>(ExpansionTableFormBase + which);
}

/// @return Whether @p form names a form of the target's table (expansionTableForm()).
[[nodiscard]] constexpr bool isExpansionTableForm(uint16_t form) noexcept
{
    return form >= ExpansionTableFormBase;
}

/// One step of an expanded pseudo-instruction's body.
struct ExpansionStep
{
    ExpansionStepKind kind = ExpansionStepKind::Instruction;        ///< What it does.
    uint16_t form = 0;                                              ///< Its target form.
    std::array<ExpansionOperand, MaxExpansionOperands> operands {}; ///< Its operands; the first `count`.
    uint8_t count = 0;                                              ///< How many operands it takes.
    uint8_t label = 0;                                              ///< Bind's and BranchTo's label.
    ExpansionAccess access = ExpansionAccess::None;                 ///< What it does to memory.
};

/// Whether a body is well formed, or what is wrong with it.
enum class ExpansionWellFormedness : uint8_t
{
    Ok,                         ///< Well formed.
    MemoryBetweenExclusivePair, ///< A memory or spill step stands between a load-exclusive and its store.
    UnpairedExclusive, ///< A load-exclusive in an open pair, a store-exclusive outside one, or one open.
    LabelOutOfRange,   ///< A label at or past MaxExpansionLabels.
    LabelBoundTwice,   ///< A label bound twice.
    LabelNeverBound,   ///< A branch to a label no step binds.
    TooManyOperands,   ///< A step of more than MaxExpansionOperands operands.
    TooManySteps,      ///< A body of more than MaxExpansionSteps steps.
};

/// @return Whether @p steps are a well-formed body: no memory or spill step between a load-exclusive and the
/// store-exclusive that closes its pair, every pair closed, no pair opened in another, and each label bound
/// once and bound where a branch names it.
[[nodiscard]] constexpr ExpansionWellFormedness isWellFormedExpansion(
    std::span<ExpansionStep const> steps) noexcept
{
    if (steps.size() > MaxExpansionSteps)
        return ExpansionWellFormedness::TooManySteps;
    auto isOpen = false;
    auto bound = std::array<bool, MaxExpansionLabels> {};
    auto branched = std::array<bool, MaxExpansionLabels> {};
    for (auto const& step: steps)
    {
        if (step.count > MaxExpansionOperands)
            return ExpansionWellFormedness::TooManyOperands;
        if (step.kind != ExpansionStepKind::Instruction)
        {
            if (step.label >= MaxExpansionLabels)
                return ExpansionWellFormedness::LabelOutOfRange;
            if (step.kind == ExpansionStepKind::Bind)
            {
                if (bound[step.label])
                    return ExpansionWellFormedness::LabelBoundTwice;
                bound[step.label] = true;
            }
            else
                branched[step.label] = true;
        }
        switch (step.access)
        {
            case ExpansionAccess::LoadExclusive:
                if (isOpen)
                    return ExpansionWellFormedness::UnpairedExclusive;
                isOpen = true;
                break;
            case ExpansionAccess::StoreExclusive:
                if (!isOpen)
                    return ExpansionWellFormedness::UnpairedExclusive;
                isOpen = false;
                break;
            case ExpansionAccess::Memory:
            case ExpansionAccess::Spill:
                if (isOpen)
                    return ExpansionWellFormedness::MemoryBetweenExclusivePair;
                break;
            case ExpansionAccess::None: break;
        }
    }
    if (isOpen)
        return ExpansionWellFormedness::UnpairedExclusive;
    for (auto const label: { 0U, 1U, 2U, 3U })
        if (branched[label] && !bound[label])
            return ExpansionWellFormedness::LabelNeverBound;
    return ExpansionWellFormedness::Ok;
}

static_assert(MaxExpansionLabels == 4, "isWellFormedExpansion() walks the labels 0 to 3");

/// The spelling of a body's steps.
namespace expansion
{
    /// The operand @p slot.
    constexpr ExpansionOperand slot(ExpansionSlot slot) noexcept
    {
        return { .slot = slot };
    }

    /// The immediate @p value.
    constexpr ExpansionOperand imm(int32_t value) noexcept
    {
        return { .slot = ExpansionSlot::Immediate, .value = value };
    }

    /// The target's table immediate @p which.
    constexpr ExpansionOperand tableImmediate(int32_t which) noexcept
    {
        return { .slot = ExpansionSlot::TableImmediate, .value = which };
    }

    /// The branch's label.
    constexpr ExpansionOperand label() noexcept
    {
        return { .slot = ExpansionSlot::Label };
    }

    /// The instruction @p form of @p operands, doing @p access to memory.
    constexpr ExpansionStep instruction(uint16_t form,
                                        std::initializer_list<ExpansionOperand> operands,
                                        ExpansionAccess access = ExpansionAccess::None) noexcept
    {
        auto step = ExpansionStep { .kind = ExpansionStepKind::Instruction,
                                    .form = form,
                                    .count = static_cast<uint8_t>(operands.size()),
                                    .access = access };
        auto position = std::size_t { 0 };
        for (auto const& operand: operands)
            if (position < MaxExpansionOperands)
                step.operands[position++] = operand;
        return step;
    }

    /// The branch @p form of @p operands (label() among them) to the local label @p target.
    constexpr ExpansionStep branchTo(uint16_t form,
                                     std::initializer_list<ExpansionOperand> operands,
                                     uint8_t target) noexcept
    {
        auto step = instruction(form, operands);
        step.kind = ExpansionStepKind::BranchTo;
        step.label = target;
        return step;
    }

    /// The local label @p target bound here.
    constexpr ExpansionStep bind(uint8_t target) noexcept
    {
        return ExpansionStep { .kind = ExpansionStepKind::Bind, .label = target };
    }
} // namespace expansion

} // namespace isoline::compiler::machine
