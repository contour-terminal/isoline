// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's rows as steps (#528): StepRows.def's rows in the shared step form (machine/Steps.hpp), one per
// selection row converted from C++, and the spelling the rows are written in. Each row is checked at build
// time (isWellFormed()); the interpreter that emits them is StepInterpreter.hpp's.

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/machine/ConstantDivision.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::arm64
{

/// arm64's slot for its zero register (wzr or xzr): machine::Slot::ClampZero, the function's zero, which on
/// arm64 is a register of its own. Read, it is 0, as a clamp selects; written, the value is discarded.
inline constexpr auto ZeroSlot = machine::Slot::ClampZero;

/// How an InstructionImmediate operand's value is computed from the IR instruction: from one of its
/// immediates or from the constant one of its operands holds (the constant a pattern folded), as it is or
/// transformed for its form's field. The width is the instruction's result type's (32 or 64 bits). A
/// transform is a computation of the operand's value alone, which the meaning tests repeat
/// (transformedImmediate()).
enum class ImmediateTransform : uint8_t
{
    AsIs,            ///< Immediate `a`, as it is.
    MaskedToWidth,   ///< Immediate `a`, masked to the width (a constant's bits).
    Constant,        ///< Operand `a`'s constant, masked to the width (a logical immediate's).
    AmountRight,     ///< Operand `a`'s constant modulo the width: a right shift's or rotate's amount.
    AmountLeft,      ///< (width − (constant mod width)) mod width: a left shift's rotation, a rotl's ror.
    ShiftLeftTopBit, ///< width − 1 − (constant mod width): lsl's ubfm top bit.
    /// The 12-bit field of operand `a`'s constant as an add/sub immediate (encodeArithmeticImmediate()), its
    /// sign dropped: the form the row picks by Fact::ImmediateEncodes says whether it adds or subtracts.
    ArithmeticImmediate12,
    ArithmeticImmediateShift, ///< That immediate's shift: 1 for lsl #12, else 0.
    // The plan of an unsigned 32-bit division by operand `a`'s constant (machine::unsignedDivision32()).
    DivisionShift,      ///< Its final right shift.
    DivisionMultiplier, ///< Its multiplier.
    Divisor,            ///< The divisor.
    DivisorMask,        ///< The divisor less 1: a power of two's remainder mask.
};

/// What a Derive step's provider derives: a register that is already the value it names, so that the step
/// emits nothing and creates nothing.
enum class Derivation : uint8_t
{
    /// The index register of the guarded address its operand (an earlier guard's result) holds: the index
    /// that guard's clamp selected, which a clampAddress dominated by it reuses.
    GuardedIndex,
};

/// @return Whether @p transform reads an operand's constant rather than an immediate of the instruction.
[[nodiscard]] constexpr bool readsOperandConstant(ImmediateTransform transform) noexcept
{
    return transform != ImmediateTransform::AsIs && transform != ImmediateTransform::MaskedToWidth;
}

/// The value of @p value under @p transform, at @p bits (32 or 64).
/// @param transform The transform.
/// @param value The immediate's bits, or the operand's constant sign-extended from its type's width.
/// @param bits The instruction's width.
/// @return The immediate the step's operand takes.
[[nodiscard]] constexpr int64_t transformedImmediate(ImmediateTransform transform,
                                                     uint64_t value,
                                                     uint64_t bits) noexcept
{
    auto const mask = bits == 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << bits) - 1;
    auto const amount = value & (bits - 1);
    switch (transform)
    {
        case ImmediateTransform::AsIs: return static_cast<int64_t>(value);
        case ImmediateTransform::Constant:
        case ImmediateTransform::MaskedToWidth: return static_cast<int64_t>(value & mask);
        case ImmediateTransform::AmountRight: return static_cast<int64_t>(amount);
        case ImmediateTransform::AmountLeft: return static_cast<int64_t>((bits - amount) % bits);
        case ImmediateTransform::ShiftLeftTopBit: return static_cast<int64_t>(bits - 1 - amount);
        case ImmediateTransform::DivisionShift:
        case ImmediateTransform::DivisionMultiplier:
        case ImmediateTransform::Divisor:
        case ImmediateTransform::DivisorMask: {
            // The row's pattern (RhsNonZeroConstant) matched a nonzero divisor.
            auto const plan = machine::unsignedDivision32(static_cast<uint32_t>(value));
            if (!plan)
                return 0;
            switch (transform)
            {
                case ImmediateTransform::DivisionShift: return plan->shift;
                case ImmediateTransform::DivisionMultiplier: return plan->multiplier;
                case ImmediateTransform::Divisor: return plan->divisor;
                default: return plan->divisor - 1;
            }
        }
        case ImmediateTransform::ArithmeticImmediate12:
        case ImmediateTransform::ArithmeticImmediateShift: {
            // The row's pattern (RhsArithmeticImmediate) matched an encodable constant.
            auto const encoded = encodeArithmeticImmediate(static_cast<int64_t>(value));
            if (!encoded)
                return 0;
            if (transform == ImmediateTransform::ArithmeticImmediate12)
                return encoded->immediate12;
            return encoded->shift == ImmediateShift::Lsl12 ? 1 : 0;
        }
    }
    return 0;
}

/// The facts arm64's selector computes of an instruction (its factsOf()); a row may name no other.
inline constexpr auto ComputedFacts =
    machine::Facts { machine::Fact::SpectreGuard,     machine::Fact::SpeculationBarrier,
                     machine::Fact::ImmediateEncodes, machine::Fact::DivisionByShift,
                     machine::Fact::DivisionAddsBack, machine::Fact::DivisorIsOne };

/// A step of StepRows.def under construction: a machine::Step, and the facts it applies under added by when()
/// and unless().
struct RowStep
{
    machine::Step step {}; ///< The step.

    /// This step, applying only where every one of @p facts holds as well.
    /// @param facts The facts.
    /// @return The step.
    template <std::same_as<machine::Fact>... Facts>
    [[nodiscard]] constexpr RowStep when(Facts... facts) const noexcept
    {
        auto result = *this;
        result.step.when = step.when.unitedWith(machine::Facts { facts... });
        return result;
    }

    /// This step, applying only where none of @p facts holds as well.
    /// @param facts The facts.
    /// @return The step.
    template <std::same_as<machine::Fact>... Facts>
    [[nodiscard]] constexpr RowStep unless(Facts... facts) const noexcept
    {
        auto result = *this;
        result.step.unless = step.unless.unitedWith(machine::Facts { facts... });
        return result;
    }
};

/// The spelling of StepRows.def's steps.
namespace stepRows
{
    using enum Mnemonic;
    using enum ConditionCode;
    using enum machine::Fact;

    // The slots a row names, by their names alone.
    inline constexpr auto Result = machine::Slot::Result;     ///< The instruction's result.
    inline constexpr auto Operand0 = machine::Slot::Operand0; ///< Its first operand.
    inline constexpr auto Operand1 = machine::Slot::Operand1; ///< Its second operand.
    inline constexpr auto Operand2 = machine::Slot::Operand2; ///< Its third operand.
    inline constexpr auto Operand3 = machine::Slot::Operand3; ///< Its fourth operand.
    inline constexpr auto General0 = machine::Slot::General0; ///< A General temporary.
    inline constexpr auto General1 = machine::Slot::General1; ///< A second General temporary.
    inline constexpr auto General2 = machine::Slot::General2; ///< A third General temporary.
    inline constexpr auto General3 = machine::Slot::General3; ///< A fourth General temporary.
    inline constexpr auto General4 = machine::Slot::General4; ///< A fifth General temporary.
    inline constexpr auto General5 = machine::Slot::General5; ///< A sixth General temporary.
    inline constexpr auto General6 = machine::Slot::General6; ///< A seventh General temporary.
    inline constexpr auto General7 = machine::Slot::General7; ///< An eighth General temporary.
    inline constexpr auto Float0 = machine::Slot::Float0;     ///< A Float temporary.
    inline constexpr auto Float1 = machine::Slot::Float1;     ///< A second Float temporary.
    inline constexpr auto Float2 = machine::Slot::Float2;     ///< A third Float temporary.
    inline constexpr auto Vector0 = machine::Slot::Vector0;   ///< A vector temporary.
    inline constexpr auto Vector1 = machine::Slot::Vector1;   ///< A second vector temporary.
    inline constexpr auto Zero = ZeroSlot;                    ///< arm64's zero register.

    // The trap codes a row traps with.
    inline constexpr auto OutOfBoundsMemoryAccess = runtime::TrapCode::OutOfBoundsMemoryAccess; ///< Its code.
    inline constexpr auto IntegerDivideByZero = runtime::TrapCode::IntegerDivideByZero;         ///< Its code.
    inline constexpr auto IntegerOverflow = runtime::TrapCode::IntegerOverflow;                 ///< Its code.

    // The widths a pseudo-instruction's width operand names.
    inline constexpr auto W32 = static_cast<int64_t>(std::to_underlying(OperandWidth::W32)); ///< 32 bits.
    inline constexpr auto X64 = static_cast<int64_t>(std::to_underlying(OperandWidth::X64)); ///< 64 bits.

    /// @p slot, written.
    constexpr machine::StepOperand def(machine::Slot slot) noexcept
    {
        return { .slot = slot, .role = machine::Role::Def };
    }

    /// @p slot, read.
    constexpr machine::StepOperand use(machine::Slot slot) noexcept
    {
        return { .slot = slot, .role = machine::Role::Use };
    }

    /// @p slot, read and written.
    constexpr machine::StepOperand useDef(machine::Slot slot) noexcept
    {
        return { .slot = slot, .role = machine::Role::UseDef };
    }

    /// @p slot, written before the step's uses are read.
    constexpr machine::StepOperand early(machine::Slot slot) noexcept
    {
        return { .slot = slot, .role = machine::Role::Early };
    }

    /// The immediate @p value.
    constexpr machine::StepOperand imm(int64_t value) noexcept
    {
        return { .slot = machine::Slot::Immediate,
                 .role = machine::Role::Value,
                 .value = static_cast<int32_t>(value) };
    }

    /// The condition @p condition.
    constexpr machine::StepOperand cond(ConditionCode condition) noexcept
    {
        return { .slot = machine::Slot::Condition,
                 .role = machine::Role::Value,
                 .value = std::to_underlying(condition) };
    }

    /// The IR instruction's immediate @p which, under @p transform.
    constexpr machine::StepOperand immediateOf(
        uint8_t which, ImmediateTransform transform = ImmediateTransform::AsIs) noexcept
    {
        return { .slot = machine::Slot::InstructionImmediate,
                 .role = machine::Role::Value,
                 .a = which,
                 .b = std::to_underlying(transform) };
    }

    /// The constant the IR instruction's operand @p which holds (a folded constant), under @p transform.
    constexpr machine::StepOperand constantOf(machine::Slot which, ImmediateTransform transform) noexcept
    {
        return { .slot = machine::Slot::InstructionImmediate,
                 .role = machine::Role::Value,
                 .a = static_cast<uint8_t>(std::to_underlying(which)
                                           - std::to_underlying(machine::Slot::Operand0)),
                 .b = std::to_underlying(transform) };
    }

    /// A step of @p kind and @p form of @p operands.
    constexpr RowStep stepOf(machine::StepKind kind,
                             uint16_t form,
                             std::initializer_list<machine::StepOperand> operands) noexcept
    {
        auto result = RowStep {};
        result.step.kind = kind;
        result.step.form = form;
        result.step.count = static_cast<uint8_t>(operands.size());
        std::ranges::copy(operands, result.step.operands.begin());
        return result;
    }

    /// The instruction @p form of @p operands, its destination first.
    constexpr RowStep instruction(Mnemonic form,
                                  std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return stepOf(machine::StepKind::Instruction, std::to_underlying(form), operands);
    }

    /// The pseudo-instruction @p form of @p operands.
    constexpr RowStep pseudo(Pseudo form, std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return stepOf(machine::StepKind::Pseudo, std::to_underlying(form), operands);
    }

    /// The trap site @p form of @p code: its condition, the code, then the rest of @p operands.
    constexpr RowStep trap(Pseudo form,
                           runtime::TrapCode code,
                           std::initializer_list<machine::StepOperand> operands) noexcept
    {
        auto result = stepOf(machine::StepKind::Trap, std::to_underlying(form), operands);
        result.step.trap = code;
        return result;
    }

    /// The result bound to @p operands, emitting nothing: def(Result), then its base, its index and its
    /// offset (an InstructionImmediate) for a guarded address, or else the registers that hold the
    /// instruction's results, in order.
    constexpr RowStep bind(std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return stepOf(machine::StepKind::Bind, 0, operands);
    }

    /// The value of @p slot, which a Derive step reads without reading its register.
    constexpr machine::StepOperand valueOf(machine::Slot slot) noexcept
    {
        return { .slot = slot, .role = machine::Role::Value };
    }

    /// The register @p derivation gives @p operands' last, into their first: def(slot), then the value it
    /// reads.
    constexpr RowStep derive(Derivation derivation,
                             std::initializer_list<machine::StepOperand> operands) noexcept
    {
        auto result = stepOf(machine::StepKind::Derive, 0, operands);
        result.step.derive = std::to_underlying(derivation);
        return result;
    }

    /// cset of @p condition into the result: csinc of the zero register on its inverse, a comparison row's
    /// last step (comparisonConditionOf()).
    constexpr RowStep cset(ConditionCode condition) noexcept
    {
        return instruction(CsincW, { def(Result), use(Zero), use(Zero), cond(*inverse(condition)) });
    }

    /// A constant into a register the register allocator may materialize again: def(slot), its value, its
    /// width (W32 or X64), as Pseudo::MoveConstant.
    constexpr RowStep constant(std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return stepOf(machine::StepKind::Constant, std::to_underlying(Pseudo::MoveConstant), operands);
    }
} // namespace stepRows

/// A row of StepRows.def: one enumerator per row, in its order.
enum class StepRowId : uint8_t
{
#define ISOLINE_ARM64_STEP_ROW(name, ...) name,
#include <isoline/compiler/arm64/StepRows.def>
#undef ISOLINE_ARM64_STEP_ROW
};

/// The most steps one arm64 row has.
inline constexpr auto MaxRowSteps = std::size_t { 16 };

/// One row of StepRows.def.
struct StepRow
{
    StepRowId row;                                   ///< The row; equal to its index.
    std::array<machine::Step, MaxRowSteps> steps {}; ///< Its steps; the first count used.
    uint8_t count = 0;                               ///< How many steps.
    machine::Facts named {};                         ///< Every fact a step of it names.
    uint8_t operandRegisters = 0; ///< Bit k for each instruction operand k a step reads as a register.

    /// @return Its steps.
    [[nodiscard]] constexpr std::span<machine::Step const> used() const noexcept
    {
        return std::span { steps }.first(count);
    }
};

/// The row @p name of @p steps.
constexpr StepRow stepRowOf(StepRowId name, std::initializer_list<RowStep> steps) noexcept
{
    auto row = StepRow { .row = name, .count = static_cast<uint8_t>(steps.size()) };
    std::ranges::copy(steps | std::views::transform(&RowStep::step), row.steps.begin());
    for (auto const& [step]: steps)
    {
        row.named = row.named.unitedWith(step.when).unitedWith(step.unless);
        // A Derive step reads its operand's value through its provider, not its register.
        if (step.kind == machine::StepKind::Derive)
            continue;
        for (auto const& operand: std::span { step.operands }.first(step.count))
        {
            auto const slots =
                std::array { operand.slot,
                             operand.slot == machine::Slot::Memory ? static_cast<machine::Slot>(operand.a)
                                                                   : machine::Slot::None,
                             operand.slot == machine::Slot::Memory ? static_cast<machine::Slot>(operand.b)
                                                                   : machine::Slot::None };
            for (auto const slot: slots)
                if (std::to_underlying(slot) >= std::to_underlying(machine::Slot::Operand0)
                    && std::to_underlying(slot) <= std::to_underlying(machine::Slot::Operand3))
                    row.operandRegisters |= static_cast<uint8_t>(
                        1U << (std::to_underlying(slot) - std::to_underlying(machine::Slot::Operand0)));
        }
    }
    return row;
}

/// Every row of StepRows.def, in StepRowId order.
inline constexpr auto StepRowTable = [] {
    using namespace stepRows;
    return std::to_array<StepRow>({
#define ISOLINE_ARM64_STEP_ROW(name, ...) stepRowOf(StepRowId::name, { __VA_ARGS__ }),
#include <isoline/compiler/arm64/StepRows.def>
#undef ISOLINE_ARM64_STEP_ROW
    });
}();

/// The row @p row.
[[nodiscard]] constexpr StepRow const& stepRow(StepRowId row) noexcept
{
    return StepRowTable[std::to_underlying(row)];
}

/// @return Whether @p step binds the result to a guarded address: a Bind step whose last operand is the
/// offset.
[[nodiscard]] constexpr bool bindsGuardedAddress(machine::Step const& step) noexcept
{
    return step.kind == machine::StepKind::Bind && step.count == 4
           && step.operands[3].slot == machine::Slot::InstructionImmediate;
}

/// @return Whether the row @p row binds its result to a guarded address (a Bind step) rather than a register.
[[nodiscard]] constexpr bool bindsAddress(StepRowId row) noexcept
{
    return std::ranges::any_of(stepRow(row).used(), bindsGuardedAddress);
}

/// @return Whether @p step is a comparison's cset (stepRows::cset()): csinc of the zero register into the
/// result.
[[nodiscard]] constexpr bool isComparisonResult(machine::Step const& step) noexcept
{
    return step.kind == machine::StepKind::Instruction && step.form == std::to_underlying(Mnemonic::CsincW)
           && step.count == 4 && step.operands[0].slot == machine::Slot::Result
           && step.operands[1].slot == ZeroSlot && step.operands[2].slot == ZeroSlot && step.when.empty()
           && step.unless.empty();
}

/// The condition under which the comparison row @p row's result is 1, the inverse of its last step's (a
/// cset); none for a row that is no comparison. A branch, a trap or a select folding the comparison emits the
/// row's steps but that last one (comparisonFlagSteps()), then reads the flags under this condition.
[[nodiscard]] constexpr std::optional<ConditionCode> comparisonConditionOf(StepRowId row) noexcept
{
    auto const steps = stepRow(row).used();
    if (steps.empty() || !isComparisonResult(steps.back()))
        return std::nullopt;
    return inverse(static_cast<ConditionCode>(steps.back().operands[3].value));
}

/// The steps of the comparison row @p row that set its flags: all but its cset (Require: a comparison).
[[nodiscard]] constexpr std::span<machine::Step const> comparisonFlagSteps(StepRowId row) noexcept
{
    auto const steps = stepRow(row).used();
    return steps.first(steps.size() - 1);
}

static_assert(std::ranges::all_of(StepRowTable,
                                  [](StepRow const& row) {
                                      return row.count <= MaxRowSteps && ComputedFacts.containsAll(row.named)
                                             && machine::isWellFormed(row.used())
                                                    == machine::WellFormedness::Ok;
                                  }),
              "every row of StepRows.def must be well formed under every combination of its facts");
static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, StepRowTable.size()),
                                  [](std::size_t index) {
                                      return std::to_underlying(StepRowTable[index].row) == index;
                                  }),
              "StepRowTable must be in StepRowId order");

} // namespace isoline::compiler::arm64
