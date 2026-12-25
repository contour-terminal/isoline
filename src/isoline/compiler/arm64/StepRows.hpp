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
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::arm64
{

/// arm64's slot for its zero register (wzr or xzr): machine::Slot::ClampZero, the function's zero, which on
/// arm64 is a register of its own. Read, it is 0, as a clamp selects; written, the value is discarded.
inline constexpr auto ZeroSlot = machine::Slot::ClampZero;

/// The facts arm64's selector computes of an instruction (its factsOf()); a row may name no other.
inline constexpr auto ComputedFacts =
    machine::Facts { machine::Fact::SpectreGuard, machine::Fact::SpeculationBarrier };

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
    inline constexpr auto Vector0 = machine::Slot::Vector0;   ///< A vector temporary.
    inline constexpr auto Vector1 = machine::Slot::Vector1;   ///< A second vector temporary.
    inline constexpr auto Zero = ZeroSlot;                    ///< arm64's zero register.

    // The trap codes a row traps with.
    inline constexpr auto OutOfBoundsMemoryAccess = runtime::TrapCode::OutOfBoundsMemoryAccess; ///< Its code.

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

    /// The IR instruction's immediate @p which, as it is.
    constexpr machine::StepOperand immediateOf(uint8_t which) noexcept
    {
        return { .slot = machine::Slot::InstructionImmediate, .role = machine::Role::Value, .a = which };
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

    /// The result as the guarded address of @p operands: def(Result), its base, its index, its offset.
    constexpr RowStep bind(std::initializer_list<machine::StepOperand> operands) noexcept
    {
        return stepOf(machine::StepKind::Bind, 0, operands);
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
inline constexpr auto MaxRowSteps = std::size_t { 8 };

/// One row of StepRows.def.
struct StepRow
{
    StepRowId row;                                   ///< The row; equal to its index.
    std::array<machine::Step, MaxRowSteps> steps {}; ///< Its steps; the first count used.
    uint8_t count = 0;                               ///< How many steps.
    machine::Facts named {};                         ///< Every fact a step of it names.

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
        row.named = row.named.unitedWith(step.when).unitedWith(step.unless);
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

/// @return Whether the row @p row binds its result to a guarded address (a Bind step) rather than a register.
[[nodiscard]] constexpr bool bindsAddress(StepRowId row) noexcept
{
    return std::ranges::any_of(
        stepRow(row).used(), [](machine::Step const& step) { return step.kind == machine::StepKind::Bind; });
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
